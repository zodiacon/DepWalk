// FixtureLib.dll: exports by name and by ordinal only, and forwarders (see FixtureLib.def)

extern "C" int Add(int a, int b) {
	return a + b;
}

extern "C" int Multiply(int a, int b) {
	return a * b;
}

extern "C" int Hidden() {
	return 42;
}
