#!/usr/bin/env bash
# Collect C++ gcov line/branch coverage for Besprited's shared document engine
# and native worker across both ctest unit tests and server integration/chaos tests.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD_DIR=${1:-"$ROOT/build-coverage"}
if [ "$#" -ge 1 ]; then shift; fi
ASEPRITE_BIN=${ASEPRITE:-aseprite}

cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DENABLE_TESTS=ON \
  -DENABLE_COVERAGE=ON \
  -DWITH_DESKTOP_INTEGRATION=OFF \
  "$@"

cmake --build "$BUILD_DIR" --target besprited-document-server document_api_tests document_editing_scenarios_tests luau_runner_tests ase_format_tests ase_tilemap_tests ase_ecosystem_compat_tests tilemap_native_tests userdata_properties_tests slice_editing_tests ergonomics_and_dynamics_tests color_management_and_quantization_tests aseprite_parity_and_ui_tests extra_formats_tests render_tests zoom_fractional_tests pointer_gesture_engine_tests sprite_tests scroll_pixels_tests

# Reset stale .gcda counters so the report reflects this run only.
find "$BUILD_DIR" -name '*.gcda' -delete

SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
  ctest --test-dir "$BUILD_DIR" -R '(document_api|document_editing_scenarios|luau_runner|ase_format|ase_tilemap|ase_ecosystem_compat|tilemap_native|userdata_properties|slice_editing|ergonomics_and_dynamics|color_management_and_quantization|aseprite_parity_and_ui|extra_formats|render|zoom_fractional|pointer_gesture_engine|sprite|scroll_pixels)_tests' --output-on-failure

WORKER="$BUILD_DIR/bin/besprited-document-server"
if command -v python3 >/dev/null && python3 -c "import websockets" 2>/dev/null; then
  ASEPRITE="$ASEPRITE_BIN" python3 "$ROOT/server/run_coverage.py" "$WORKER" --no-html
fi

echo "=== C++ gcov summary for shared-document modules ==="
for obj in \
  "$BUILD_DIR/src/CMakeFiles/besprited-document-server.dir/main/document_server.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/document_engine.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/document_inspection.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/luau_runner.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/file/ase_format.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/file/psd_format.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/file/svg_format.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/file/css_format.cpp.o" \
  "$BUILD_DIR/src/doc/CMakeFiles/doc-lib.dir/tileset.cpp.o" \
  "$BUILD_DIR/src/doc/CMakeFiles/doc-lib.dir/color_management.cpp.o" \
  "$BUILD_DIR/src/doc/CMakeFiles/doc-lib.dir/octree_map.cpp.o" \
  "$BUILD_DIR/src/app/CMakeFiles/app-lib.dir/tools/gradient.cpp.o" \
  "$BUILD_DIR/src/render/CMakeFiles/render-lib.dir/zoom.cpp.o" \
  "$BUILD_DIR/src/she/CMakeFiles/she.dir/pointer_gesture_engine.cpp.o"; do
  if [ -f "${obj%.o}.o" ] && [ -f "${obj%.o}.gcno" ]; then
    echo "--- $(basename "$obj") ---"
    (cd "$(dirname "$obj")" && gcov -b -n "$(basename "$obj")" | grep -A3 -E "File '.*(document_server|document_engine|document_inspection|luau_runner|ase_format|psd_format|svg_format|css_format|tileset|color_management|octree_map|gradient|zoom|pointer_gesture_engine)\.cpp'" || true)
  fi
done
