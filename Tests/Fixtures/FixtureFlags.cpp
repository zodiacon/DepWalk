// FixtureFlags.exe and FixtureFlagsApp.exe: import Add from FixtureLib.dll, beside them, with dependent load flags
// (/DEPENDENTLOADFLAG) of System32 only (0x800: FixtureLib isn't found, and the program doesn't start), or of the
// application's folder and System32 (0xA00: it runs)

extern "C" __declspec(dllimport) int Add(int, int);

int main() {
	return Add(1, 2) == 3 ? 0 : 1;
}
