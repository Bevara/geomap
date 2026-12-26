# geomap
This filter draws geographic data as a picture of 1024 x 768 pixels: GeoJSON, KML, KMZ, GPX, ESRI Shapefile (.shp), GeoPackage, and the maps made of tiles, PMTiles, MBTiles and vector tiles (.mvt). Points, lines and surfaces are drawn on a grid of coordinates, with their names and colours; there is no map underneath. Of a map made of tiles, the zoom that fits the picture is drawn, as a street map when its layers are those of a usual schema.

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
| PMTiles | version 3: shapes (MVT), or PNG, JPEG and WebP pictures | versions 1 and 2, Brotli and Zstandard, AVIF pictures, MapLibre tiles (MLT) |
| MBTiles | the same tiles, in the plain table or in the two of the usual writers | interaction grids (UTFGrid) |
| .mvt | one vector tile alone, compressed or not, without coordinates | |

## Maps made of tiles

A street map has no colours of its own: a style, in another file, gives them. Here
the layers of OpenMapTiles, Protomaps, Shortbread and Mapbox Streets are drawn with
the colours of this filter: grounds, water, buildings, roads, borders, and the names of places.
Shops, house numbers and names of streets are left out. A layer that is none of theirs
has a colour of its own, with its outlines and the names of its points.

The picture shows all of the area, at the zoom that suits its size. The whole file
is read, so a map of a country is to be cut first (`pmtiles extract`). The author of
the map, when the file names one, is written at the bottom.

The shapes of 79 tiles were compared with those of `mapbox-vector-tile`, cut by
GEOS: same lengths, areas and points. The same tiles in PMTiles and in three kinds of MBTiles give the same picture. 5,000 damaged
files were read under AddressSanitizer without a fault.

Tiles that are WebP pictures are sent to the filter `libwebp`, which is loaded for them
only; PNG and JPEG are read here.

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
