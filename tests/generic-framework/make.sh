#!/bin/sh
# Rebuilds the fixture Outer.framework on macOS: a versioned framework with a nested one, neither of which names an
# executable in Info.plist. codesign then takes Info.plist as the main file and seals the binary as a resource.
# Run in an empty directory. The signature is ad hoc.
set -e
make_framework() { # <path> <name> <identifier>
	mkdir -p "$1/Versions/A/Resources"
	ln -s A "$1/Versions/Current"
	ln -s "Versions/Current/$2" "$1/$2"
	ln -s Versions/Current/Resources "$1/Resources"
	printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>%s</string><key>CFBundlePackageType</key><string>FMWK</string></dict></plist>\n' "$3" > "$1/Versions/A/Resources/Info.plist"
	echo "sealed in $2" > "$1/Versions/A/Resources/sealed.txt"
	echo "int $2(void) { return 1; }" > code.c
	clang -dynamiclib -target x86_64-apple-macos10.14 -Os code.c -o "$1/Versions/A/$2"
	rm code.c
	codesign -s - "$1/Versions/A/$2"
}
make_framework Outer.framework Outer org.darlinghq.tests.outer
make_framework Outer.framework/Versions/A/Frameworks/Inner.framework Inner org.darlinghq.tests.inner
codesign -s - Outer.framework/Versions/A/Frameworks/Inner.framework
codesign -s - Outer.framework
codesign --verify --strict --deep -vv Outer.framework
