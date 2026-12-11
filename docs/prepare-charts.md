The following commands download and prepare NY charts (100nm radius):

```bash
chartplotter --download-radius -74.0060,40.7128,100
chartplotter --offline --prepare-jobs 8 --prepare-cached \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
chartplotter --offline --prepare-jobs 8 --prepare-relief \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
```

Then running the chartplotter is done:

```bash
chartplotter --offline --safety-depth 10 --safety-contour 10 \
  --shallow-contour 2 --deep-contour 30 --depth-shades 4
```
