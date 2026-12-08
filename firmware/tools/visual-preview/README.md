# Visual renderer preview

This host-only fixture compiles the production renderer against a minimal
`M5Canvas` raster implementation. It does not add a device diagnostic mode.

The histogram preview is deliberately enlarged for inspection. Its values are
calculated by the production `AudioHistogram` from deterministic 16 kHz PCM;
the bars are an amplitude history, not frequency bins.

From the firmware directory:

```sh
mkdir -p artifacts/ui /tmp/cardputer-visual-preview
c++ -std=c++11 -Itools/visual-preview -Iinclude \
  tools/visual-preview/main.cpp src/visuals/visual_renderers.cpp \
  -o /tmp/cardputer-visual-preview/render
/tmp/cardputer-visual-preview/render \
  artifacts/ui/recording-histogram-preview-v1.3.ppm \
  artifacts/ui/idle-mascot-preview-v1.3.ppm
```
