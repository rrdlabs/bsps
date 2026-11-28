# bsps

A collection of reusable, drop-in **board support packages (BSPs)** for
ESP-IDF, packaged as standalone components so the same hardware bring-up can be
shared between firmware projects.

## Boards

| Directory | Board | Target |
|---|---|---|
| [`esp32-s3-touch-amoled-1.8v1/`](esp32-s3-touch-amoled-1.8v1/) | Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1) | ESP32-S3 |

## Using a BSP

Point `EXTRA_COMPONENT_DIRS` at this repository and add the board component to
your component requirements:

```cmake
# project CMakeLists.txt
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../bsps")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(my_project)
```

```cmake
# main/CMakeLists.txt
idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp32-s3-touch-amoled-1.8v1)
```

Each board directory is a complete component with its own `CMakeLists.txt`,
`Kconfig`, `idf_component.yml`, public headers and (optional) example project.
See the board's `README.md` for pinout, APIs and required `sdkconfig.defaults`.

## Repository layout

```
bsps/
├── esp32-s3-touch-amoled-1.8v1/
│   ├── CMakeLists.txt
│   ├── Kconfig
│   ├── idf_component.yml
│   ├── esp32_s3_touch_amoled_1_8.c
│   ├── include/bsp/*.h
│   ├── priv_include/bsp_err_check.h
│   └── examples/hello_amoled/
└── README.md
```

## License

Each BSP is licensed under Apache-2.0 unless its own directory says otherwise.
Third-party attributions are recorded in each component's `NOTICE` file.
