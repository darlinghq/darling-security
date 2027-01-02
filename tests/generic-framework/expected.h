/* recorded on macOS 26.7.3 (x86_64): the program built with -DRECORD prints these lines */
static const int expected[] = {
	0, /* unchanged, framework, default */
	0, /* unchanged, framework, strict, nested */
	0, /* unchanged, version, default */
	0, /* unchanged, version, strict, nested */
	-67030, /* changed Info.plist, framework, default */
	-67030, /* changed Info.plist, framework, strict, nested */
	-67030, /* changed Info.plist, version, default */
	-67030, /* changed Info.plist, version, strict, nested */
	-67028, /* removed Info.plist, framework, default */
	-67028, /* removed Info.plist, framework, strict, nested */
	-67028, /* removed Info.plist, version, default */
	-67028, /* removed Info.plist, version, strict, nested */
	-67054, /* changed resource, framework, default */
	-67054, /* changed resource, framework, strict, nested */
	-67054, /* changed resource, version, default */
	-67054, /* changed resource, version, strict, nested */
	-67054, /* added resource, framework, default */
	-67054, /* added resource, framework, strict, nested */
	-67054, /* added resource, version, default */
	-67054, /* added resource, version, strict, nested */
	-67054, /* removed resource, framework, default */
	-67054, /* removed resource, framework, strict, nested */
	-67054, /* removed resource, version, default */
	-67054, /* removed resource, version, strict, nested */
	0, /* changed binary, framework, default */
	-67010, /* changed binary, framework, strict, nested */
	0, /* changed binary, version, default */
	-67010, /* changed binary, version, strict, nested */
	-67054, /* added file beside the binary, framework, default */
	-67054, /* added file beside the binary, framework, strict, nested */
	-67054, /* added file beside the binary, version, default */
	-67054, /* added file beside the binary, version, strict, nested */
	0, /* changed nested resource, framework, default */
	-67054, /* changed nested resource, framework, strict, nested */
	0, /* changed nested resource, version, default */
	-67054, /* changed nested resource, version, strict, nested */
	0, /* added nested resource, framework, default */
	-67054, /* added nested resource, framework, strict, nested */
	0, /* added nested resource, version, default */
	-67054, /* added nested resource, version, strict, nested */
	-67030, /* changed nested Info.plist, framework, default */
	-67030, /* changed nested Info.plist, framework, strict, nested */
	-67030, /* changed nested Info.plist, version, default */
	-67030, /* changed nested Info.plist, version, strict, nested */
	-67054, /* removed nested framework, framework, default */
	-67054, /* removed nested framework, framework, strict, nested */
	-67054, /* removed nested framework, version, default */
	-67054, /* removed nested framework, version, strict, nested */
};
