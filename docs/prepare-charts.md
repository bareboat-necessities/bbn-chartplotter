The following commands download and prepare NY charts (100nm radius):

```bash
chartplotter --download-radius -74.0060,40.7128,100
chartplotter --offline --prepare-jobs 8 --prepare-cached
chartplotter --offline --prepare-jobs 8 --prepare-relief
```
