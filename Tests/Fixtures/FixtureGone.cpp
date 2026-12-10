// FixtureGone.dll: built into a folder of its own (Gone), where the loader doesn't look for FixtureApp's imports

extern "C" int GoneFunc() {
	return 1;
}
