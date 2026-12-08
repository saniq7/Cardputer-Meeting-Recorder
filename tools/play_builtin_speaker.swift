#!/usr/bin/env swift

import AudioToolbox
import AVFoundation
import CoreAudio
import Foundation

private let processGain: Float = 0.35
private let maximumPlaybackSeconds = 300.0

private struct PlaybackFailure: Error, CustomStringConvertible {
    let description: String

    init(_ description: String) {
        self.description = description
    }
}

private func check(_ status: OSStatus, _ operation: String) throws {
    guard status == noErr else {
        throw PlaybackFailure("\(operation) failed (OSStatus \(status))")
    }
}

private func propertySize(
    object: AudioObjectID,
    selector: AudioObjectPropertySelector,
    scope: AudioObjectPropertyScope
) throws -> UInt32 {
    var address = AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain
    )
    var size: UInt32 = 0
    try check(
        AudioObjectGetPropertyDataSize(object, &address, 0, nil, &size),
        "read CoreAudio property size"
    )
    return size
}

private func uint32Property(
    object: AudioObjectID,
    selector: AudioObjectPropertySelector,
    scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal
) throws -> UInt32 {
    var address = AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain
    )
    var value: UInt32 = 0
    var size = UInt32(MemoryLayout<UInt32>.size)
    try check(
        AudioObjectGetPropertyData(object, &address, 0, nil, &size, &value),
        "read CoreAudio UInt32 property"
    )
    return value
}

private func stringProperty(
    object: AudioObjectID,
    selector: AudioObjectPropertySelector
) -> String? {
    var address = AudioObjectPropertyAddress(
        mSelector: selector,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var value: CFString?
    var size = UInt32(MemoryLayout<CFString?>.size)
    let status = withUnsafeMutablePointer(to: &value) { pointer in
        AudioObjectGetPropertyData(
            object, &address, 0, nil, &size, pointer
        )
    }
    return status == noErr ? value as String? : nil
}

private func audioDevices() throws -> [AudioDeviceID] {
    var address = AudioObjectPropertyAddress(
        mSelector: kAudioHardwarePropertyDevices,
        mScope: kAudioObjectPropertyScopeGlobal,
        mElement: kAudioObjectPropertyElementMain
    )
    var size = try propertySize(
        object: AudioObjectID(kAudioObjectSystemObject),
        selector: kAudioHardwarePropertyDevices,
        scope: kAudioObjectPropertyScopeGlobal
    )
    let count = Int(size) / MemoryLayout<AudioDeviceID>.size
    var devices = [AudioDeviceID](repeating: 0, count: count)
    let status = devices.withUnsafeMutableBytes { bytes in
        AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &address,
            0,
            nil,
            &size,
            bytes.baseAddress!
        )
    }
    try check(status, "enumerate CoreAudio devices")
    return devices
}

private func hasOutputStreams(_ device: AudioDeviceID) -> Bool {
    guard let size = try? propertySize(
        object: device,
        selector: kAudioDevicePropertyStreams,
        scope: kAudioObjectPropertyScopeOutput
    ) else {
        return false
    }
    return size >= UInt32(MemoryLayout<AudioStreamID>.size)
}

private func builtInOutputDevice() throws -> AudioDeviceID {
    let candidates = try audioDevices().filter { device in
        hasOutputStreams(device) &&
            (try? uint32Property(
                object: device,
                selector: kAudioDevicePropertyTransportType
            )) == kAudioDeviceTransportTypeBuiltIn
    }
    guard !candidates.isEmpty else {
        throw PlaybackFailure("no built-in Mac output device is available")
    }
    if candidates.count == 1 {
        return candidates[0]
    }

    let speakers = candidates.filter { device in
        let uid = stringProperty(
            object: device,
            selector: kAudioDevicePropertyDeviceUID
        ) ?? ""
        let name = stringProperty(
            object: device,
            selector: kAudioObjectPropertyName
        ) ?? ""
        return uid.localizedCaseInsensitiveContains("speaker") ||
            name.localizedCaseInsensitiveContains("speaker") ||
            name.localizedCaseInsensitiveContains("динамик")
    }
    guard speakers.count == 1 else {
        throw PlaybackFailure(
            "built-in output is ambiguous; refusing to choose another device"
        )
    }
    return speakers[0]
}

private func play(_ path: String) throws {
    let url = URL(fileURLWithPath: path)
    var isDirectory: ObjCBool = false
    guard FileManager.default.fileExists(
        atPath: url.path, isDirectory: &isDirectory
    ), !isDirectory.boolValue else {
        throw PlaybackFailure("audio file does not exist: \(path)")
    }

    let file: AVAudioFile
    do {
        file = try AVAudioFile(forReading: url)
    } catch {
        throw PlaybackFailure("cannot open audio file: \(error.localizedDescription)")
    }
    let sampleRate = file.processingFormat.sampleRate
    let duration = sampleRate > 0 ? Double(file.length) / sampleRate : 0
    guard duration > 0, duration <= maximumPlaybackSeconds else {
        throw PlaybackFailure("audio duration must be between 0 and 300 seconds")
    }

    let device = try builtInOutputDevice()
    let engine = AVAudioEngine()
    let player = AVAudioPlayerNode()
    engine.attach(player)

    guard let outputUnit = engine.outputNode.audioUnit else {
        throw PlaybackFailure("AVAudioEngine output AudioUnit is unavailable")
    }
    var selectedDevice = device
    try check(
        AudioUnitSetProperty(
            outputUnit,
            kAudioOutputUnitProperty_CurrentDevice,
            kAudioUnitScope_Global,
            0,
            &selectedDevice,
            UInt32(MemoryLayout<AudioDeviceID>.size)
        ),
        "route this process to built-in speakers"
    )

    engine.connect(
        player,
        to: engine.mainMixerNode,
        format: file.processingFormat
    )
    engine.mainMixerNode.outputVolume = processGain
    engine.prepare()
    do {
        try engine.start()
    } catch {
        throw PlaybackFailure("cannot start audio output: \(error.localizedDescription)")
    }

    let completed = DispatchSemaphore(value: 0)
    player.scheduleFile(
        file,
        at: nil,
        completionCallbackType: .dataPlayedBack
    ) { _ in
        completed.signal()
    }
    player.play()
    let result = completed.wait(timeout: .now() + duration + 10.0)
    player.stop()
    engine.stop()
    guard result == .success else {
        throw PlaybackFailure("audio playback did not finish before the deadline")
    }
}

guard CommandLine.arguments.count == 2 else {
    FileHandle.standardError.write(
        Data("usage: play_builtin_speaker AUDIO_FILE\n".utf8)
    )
    exit(2)
}

do {
    try play(CommandLine.arguments[1])
} catch {
    FileHandle.standardError.write(Data("error: \(error)\n".utf8))
    exit(1)
}
