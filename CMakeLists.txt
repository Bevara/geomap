cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(GEOMAP_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_geomap.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_json.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_xml.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_shp.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_gpkg.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_tiles.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_draw.c
        ${CMAKE_CURRENT_SOURCE_DIR}/geo_font.c
)

# stb_image (its inflate, PNG and JPEG) and stb_truetype are single files, in
# include/. libwebpdecoder reads the tiles that are WebP pictures.
SET(GEOMAP_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libwebpdecoder.a
)

SET(GEOMAP_INC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/geo_font.c PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fonts/sans.ttf")

add_filter(geomap
        "${GEOMAP_SRC}"
        "${GEOMAP_LIBS}"
        []
        ""
        "${GEOMAP_INC}"
        ""
        "1")
