// FixtureClean.exe: its only import, from FixtureLib.dll, resolves. No C runtime, so it imports nothing from
// the system, whose own DLLs delay-load modules that aren't always installed. It's never run.

extern "C" __declspec(dllimport) int Add(int, int);

extern "C" int Start() {
	return Add(1, 2);
}
