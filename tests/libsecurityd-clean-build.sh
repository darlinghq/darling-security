#!/bin/sh
# Host test: libsecurityd's generated C file must come back after "make clean".
# Uses the real CMakeLists.txt with stand-ins for Darling's own CMake functions.
set -eu
src=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir "$tmp/project"
echo 'int generated;' > "$tmp/project/stub.c"
cat > "$tmp/project/CMakeLists.txt" <<EOF
cmake_minimum_required(VERSION 3.13)
project(test C)
function(create_symlink target output)
	execute_process(COMMAND ln -sfn "\${target}" "\${output}")
endfunction()
function(mig defs)
	string(REPLACE ".defs" "" name "\${defs}")
	get_filename_component(bare "\${name}" NAME)
	set(out "\${CMAKE_CURRENT_BINARY_DIR}/\${name}\${MIG_USER_SOURCE_SUFFIX}")
	add_custom_command(OUTPUT "\${out}" COMMAND \${CMAKE_COMMAND} -E copy "\${CMAKE_SOURCE_DIR}/stub.c" "\${out}")
	add_library(\${bare}_xtrace_mig INTERFACE)
endfunction()
function(target_include_directories)
endfunction()
function(add_macos_legacy_lib name)
	if (name STREQUAL "securityd_ucspc")
		cmake_parse_arguments(LIB "" "" "SOURCES" \${ARGN})
		add_library(\${name} STATIC \${LIB_SOURCES})
	endif()
endfunction()
add_subdirectory("$src/OSX/libsecurityd" libsecurityd)
EOF

cmake -S "$tmp/project" -B "$tmp/build" > "$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
for step in first after-clean; do
	if ! cmake --build "$tmp/build" --target securityd_ucspc > "$tmp/log" 2>&1; then
		cat "$tmp/log"
		echo "FAIL $step build"
		exit 1
	fi
	cmake --build "$tmp/build" --target clean > /dev/null
done
echo PASS
