# Forecast fixtures

* [NOAA GFS](https://github.com/jswhit/pygrib/blob/master/sampledata/gfs.grb), initialized 2011-10-08 00 UTC. The two original GRIB2 messages starting at byte offsets 2574914 and 3779375 contain paired 10 m U/V and mean sea level pressure at +72 h. NCEP public domain data.
* [NOAA ETA](https://github.com/jswhit/pygrib/blob/master/sampledata/eta.grb), NCEP public domain, 2004-12-08 12 UTC. Extract the two-component physical message with `dd if=eta.grb bs=1 skip=74613 count=7812 of=eta.grib2`. At its first cell (12.19° N, 133.459° W), ecCodes reports −9 and 0 m/s relative to the grid. With standard parallels at 25° N and central meridian 95° W, the wind direction from true north is 90° + (−133.459° + 95°) sin(25°) = 73.7465°.
* The synthetic polar Lambert test relocates the ETA grid with ecCodes 2.41. It tests the projection envelope only. Generate it with `grib_set -s latitudeOfFirstGridPointInDegrees=55,longitudeOfFirstGridPointInDegrees=210,Latin1InDegrees=75,Latin2InDegrees=75,LaDInDegrees=75 eta.grib2 polar-lambert.grib2`.
* [NOAA GDAS wave](https://github.com/NOAA-EMC/NCEPLIBS-g2c/blob/develop/tests/data/gdaswave.t00z.wcoast.0p16.f000.grib2). NCEP public domain data. Extracted with `grib_copy -w shortName=swh`, retaining the bitmap and JPEG2000 packing.
* The tiny GRIB1 series uses ECMWF ecCodes 2.41's regular_ll_sfc_grib1.tmpl (Apache 2.0, copyright ECMWF). Generate with the following commands.

```sh
for h in 0 1 7; do
    grib_set -s step=$h -d $((280+h)) /usr/share/eccodes/samples/regular_ll_sfc_grib1.tmpl /tmp/t$h
done
cat /tmp/t0 /tmp/t1 /tmp/t7 > steps.grib1
```

Reference GFS values come from `grib_get -l 37.5,-125,1 -p shortName gfs.grib2`. Compare decoded chart samples against 3.58 m/s east, -1.60 m/s north and 101544 Pa.
