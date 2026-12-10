// FixtureApp.exe: imports what DepWalk must report as problems. It's never run.
//   FixtureLib.dll: Add and Multiply by name, Hidden by ordinal (3), the forwarders FwdByName (to kernel32's
//     GetTickCount), FwdByOrdinal and FwdNoName (to FixtureGone's ordinal 1; FwdNoName is imported by ordinal, 7)
//     and FwdMissing (to a function kernel32 doesn't have)
//   FixtureGone.dll: GoneFunc; the DLL isn't where the loader looks
//   FixtureDelay.dll: DelayFunc, delay-loaded

extern "C" {
	__declspec(dllimport) int Add(int, int);
	__declspec(dllimport) int Multiply(int, int);
	__declspec(dllimport) int Hidden();
	__declspec(dllimport) int FwdByName();
	__declspec(dllimport) int FwdByOrdinal();
	__declspec(dllimport) int FwdMissing();
	__declspec(dllimport) int FwdNoName();
	__declspec(dllimport) int GoneFunc();
	__declspec(dllimport) int DelayFunc();
}

int main(int argc, char**) {
	if (argc < 1000)
		return 0;
	return Add(1, 2) + Multiply(3, 4) + Hidden() + FwdByName() + FwdByOrdinal() + FwdMissing() + FwdNoName()
		+ GoneFunc() + DelayFunc();
}
