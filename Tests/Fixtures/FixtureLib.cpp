// FixtureLib.dll: exports by name (one C++, decorated) and by ordinal only, and forwarders (see FixtureLib.def), and a
// TLS callback

extern "C" int Add(int a, int b) {
	return a + b;
}

extern "C" int Multiply(int a, int b) {
	return a * b;
}

extern "C" int Hidden() {
	return 42;
}

// exported by its decorated name, ?Decorated@@YAHH@Z
int Decorated(int value) {
	return value;
}

//
// a TLS directory with one callback, which is exported too, so the tests know its address. The linker makes the
// image's TLS directory of the symbol _tls_used, which the C runtime would define
//
typedef void(__stdcall* TlsCallbackType)(void*, unsigned long, void*);

extern "C" void __stdcall TlsCallback(void*, unsigned long, void*) {
}

// IMAGE_TLS_DIRECTORY, without its header: no data template, no zero fill
struct TlsDirectory {
	void const* StartAddressOfRawData;
	void const* EndAddressOfRawData;
	unsigned long* AddressOfIndex;
	TlsCallbackType const* AddressOfCallBacks;
	unsigned long SizeOfZeroFill;
	unsigned long Characteristics;
};

static unsigned long TlsIndex;
static TlsCallbackType const TlsCallbacks[] = { TlsCallback, nullptr };

// extern: a const object is internal otherwise, and the linker wouldn't see it
extern "C" extern const TlsDirectory _tls_used = { nullptr, nullptr, &TlsIndex, TlsCallbacks, 0, 0 };

// nothing refers to it, and it would be discarded (x86 names have a leading underscore)
#ifdef _M_IX86
#pragma comment(linker, "/include:__tls_used")
#else
#pragma comment(linker, "/include:_tls_used")
#endif
