# Web UI Build

if(NOT CONFIG_DALI2MQTT_ENABLE_WEBUI)
    message(STATUS "WebUI is disabled.")
    return()
endif()

set(WEBUI_SOURCE_DIR ${CMAKE_SOURCE_DIR}/src/DaliMQTT/webui)
set(WEBUI_BUILD_DIR ${WEBUI_SOURCE_DIR}/dist)
set(WEBUI_GZ_ASSETS
        "${WEBUI_BUILD_DIR}/index.html.gz"
        "${WEBUI_BUILD_DIR}/app.js.gz"
        "${WEBUI_BUILD_DIR}/app.css.gz"
)

option(USE_PREBUILT_WEBUI "Skip npm build and use prebuilt WebUI assets from dist/" OFF)

find_program(NPM_EXECUTABLE NAMES npm npm.cmd)
if(NPM_EXECUTABLE AND NOT USE_PREBUILT_WEBUI)
    message(STATUS "Found npm: ${NPM_EXECUTABLE}")

    file(GLOB_RECURSE WEBUI_SRC_FILES
            "${WEBUI_SOURCE_DIR}/js/*"
            "${WEBUI_SOURCE_DIR}/index.html"
            "${WEBUI_SOURCE_DIR}/vite.config.ts"
            "${WEBUI_SOURCE_DIR}/vite.js"
    )

    add_custom_command(
            OUTPUT ${WEBUI_SOURCE_DIR}/node_modules/.uptodate_placeholder
            COMMAND ${NPM_EXECUTABLE} install
            COMMAND ${CMAKE_COMMAND} -E touch ${WEBUI_SOURCE_DIR}/node_modules/.uptodate_placeholder
            WORKING_DIRECTORY ${WEBUI_SOURCE_DIR}
            DEPENDS ${WEBUI_SOURCE_DIR}/package.json
            COMMENT "Installing Web UI dependencies..."
    )

    add_custom_command(
            OUTPUT ${WEBUI_GZ_ASSETS}
            COMMAND ${NPM_EXECUTABLE} run build
            WORKING_DIRECTORY ${WEBUI_SOURCE_DIR}
            DEPENDS ${WEBUI_SRC_FILES} ${WEBUI_SOURCE_DIR}/node_modules/.uptodate_placeholder
            COMMENT "Building and compressing Web UI..."
    )

    add_custom_target(webui_assets DEPENDS
            ${WEBUI_GZ_ASSETS}
    )

    foreach(asset ${WEBUI_GZ_ASSETS})
        target_add_binary_data(${app} "${asset}" BINARY)
    endforeach()

    add_dependencies(${app} webui_assets)
    message(STATUS "Web UI embedded Gzip assets configured.")

elseif(EXISTS "${WEBUI_BUILD_DIR}/index.html.gz" AND
       EXISTS "${WEBUI_BUILD_DIR}/app.js.gz" AND
       EXISTS "${WEBUI_BUILD_DIR}/app.css.gz")

    if(USE_PREBUILT_WEBUI)
        message(STATUS "Using prebuilt WebUI assets (-DUSE_PREBUILT_WEBUI=ON).")
    else()
        message(WARNING "'npm' not found. Falling back to prebuilt WebUI assets in '${WEBUI_BUILD_DIR}'.")
    endif()

    foreach(asset ${WEBUI_GZ_ASSETS})
        target_add_binary_data(${app} "${asset}" BINARY)
    endforeach()

else()
    message(FATAL_ERROR
            "'npm' was not found and prebuilt WebUI assets are missing in '${WEBUI_BUILD_DIR}'.\n"
            "Install Node.js/npm or build with -DDISABLE_WEBUI=ON."
    )
endif()