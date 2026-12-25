# geomap
This filter draws geographic data as a picture of 1024 x 768 pixels: GeoJSON, KML, KMZ, GPX, ESRI Shapefile (.shp) and GeoPackage.

Points, lines and surfaces are drawn with their names and colours, on a grid of
coordinates and with a scale. There is no map underneath: nothing is fetched
from the network. Longitudes and latitudes are drawn in the projection of web
maps (spherical Mercator), other coordinates as they are. Shapes on both sides
of the 180th meridian are brought together.

| Format | Read | Not read |
|---|---|---|
| GeoJSON | geometries, features and collections, one per line too; names, and the colours of simplestyle | TopoJSON; projections, unless the coordinates themselves show there is one |
| KML, KMZ | placemarks of any geometry, Google's tracks, shared styles, hidden places | network links, pictures laid on the ground, icons, 3D models, UTF-16 |
| GPX | tracks, routes and waypoints, with a colour each | elevations and times, UTF-16 |
| Shapefile | every type, with measures and heights left out | names (.dbf) and projection (.prj), which are in other files |
| GeoPackage | every layer of shapes, curves included; web map coordinates are brought to degrees | pictures (tiles); layers in other coordinates than the first one, unless all are in degrees or web map coordinates |

The names use one font, for the Latin, Greek and Cyrillic letters; a name in
another script is not written.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute geomap_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
