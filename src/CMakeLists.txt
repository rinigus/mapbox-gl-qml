### Sets QT_INSTALL_QML to the directory where QML Plugins should be installed
function(FindQtInstallQml)
    find_program(QMAKE NAMES qmake-qt${QT_VERSION_MAJOR} qmake qmake${QT_VERSION_MAJOR})
    if(NOT QMAKE)
	message(FATAL_ERROR "qmake not found")
    endif()
    execute_process(
        COMMAND ${QMAKE} -query QT_INSTALL_QML
        OUTPUT_VARIABLE PROC_RESULT
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    set(QT_INSTALL_QML ${PROC_RESULT} PARENT_SCOPE)
endfunction()

set(SRC
	qquickitemmapboxgl.cpp
	basenode.cpp
	basetexturenode.cpp
	qt5/texturenode.cpp
	qt5/textureplain.cpp
	qt6/texturenodeopengl.cpp
	sync.cpp
	plugin/mapboxglextensionplugin.cpp
	qmaplibre/map.cpp)
set(HEADERS
	macros.h
	sync.h
	basenode.h
	basetexturenode.h
	qt5/texturenode.h
	qt5/textureplain.h
	qt6/texturenodeopengl.h
	qquickitemmapboxgl.h
	plugin/mapboxglextensionplugin.h
	qmaplibre/map_p.h
	qmaplibre/map_api.h)

add_library(qmlmapboxglplugin SHARED ${SRC} ${HEADERS})

target_include_directories(qmlmapboxglplugin PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/qmaplibre
	${MAPLIBRE_NATIVE_C_INCLUDE_DIR})

target_link_libraries(qmlmapboxglplugin PRIVATE
	Qt${QT_VERSION_MAJOR}::Gui
	Qt${QT_VERSION_MAJOR}::Qml
	Qt${QT_VERSION_MAJOR}::Quick
	Qt${QT_VERSION_MAJOR}::Positioning
	Qt${QT_VERSION_MAJOR}::Sql
	Qt${QT_VERSION_MAJOR}::Svg
	${MAPLIBRE_NATIVE_C_LIBRARY}
	EGL
	GLESv2)

if(USE_CURL_SSL)
	add_definitions(-DUSE_CURL_SSL=1)
	target_link_libraries(qmlmapboxglplugin PRIVATE
		PkgConfig::CURL
		PkgConfig::OPENSSL)
endif()

if(NOT DEFINED QT_INSTALL_QML)
	FindQtInstallQml()
	message(STATUS "Found QT_INSTALL_QML path: ${QT_INSTALL_QML}")
endif()

install(FILES 
	plugin/MapboxMapGestureArea.qml
	plugin/qmldir
	DESTINATION ${QT_INSTALL_QML}/MapboxMap/)
install(TARGETS qmlmapboxglplugin DESTINATION ${QT_INSTALL_QML}/MapboxMap/)
