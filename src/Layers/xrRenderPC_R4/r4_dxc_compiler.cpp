#include "stdafx.h"
#include "r4_dxc_compiler.h"

#if defined(USE_DX11) || defined(USE_DX12)

#include <dxcapi.h>
#include <wrl/client.h>
#include <atomic>
#include <chrono>

using Microsoft::WRL::ComPtr;

namespace xrShaderCompiler
{
	namespace
	{
		HMODULE              s_hDxcDll       = nullptr;
		DxcCreateInstanceProc s_pCreateInst  = nullptr;
		bool                 s_bInitAttempted = false;
		std::string          s_loadedPath;

		std::wstring Utf8ToWide(const char* s)
		{
			if (!s || !s[0]) return L"";
			const int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
			if (len <= 1) return L"";
			std::wstring out(size_t(len - 1), L'\0');
			MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), len);
			return out;
		}

		std::string WideToUtf8(const wchar_t* ws)
		{
			if (!ws || !ws[0]) return "";
			const int len = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
			if (len <= 1) return "";
			std::string out(size_t(len - 1), '\0');
			WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), len, nullptr, nullptr);
			return out;
		}

		// Custom IDxcIncludeHandler backed by X-Ray's VFS ($game_shaders$/r3/).
		class CXrDxcIncludeHandler final : public IDxcIncludeHandler
		{
			std::atomic<ULONG> m_refCount{1};
			IDxcUtils*         m_pUtils = nullptr;

		public:
			explicit CXrDxcIncludeHandler(IDxcUtils* pUtils) : m_pUtils(pUtils) {}

			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
			{
				if (!ppvObject) return E_POINTER;
				if (riid == __uuidof(IUnknown) || riid == __uuidof(IDxcIncludeHandler))
				{
					*ppvObject = static_cast<IDxcIncludeHandler*>(this);
					AddRef();
					return S_OK;
				}
				*ppvObject = nullptr;
				return E_NOINTERFACE;
			}

			ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refCount; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG r = --m_refCount;
				if (r == 0) delete this;
				return r;
			}

			HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR pFilename, IDxcBlob** ppIncludeSource) override
			{
				if (!pFilename || !ppIncludeSource || !m_pUtils)
					return E_INVALIDARG;
				*ppIncludeSource = nullptr;

				std::string rel = WideToUtf8(pFilename);
				// DXC prepends "./" or ".\\" to relative includes; strip leading dot-slash.
				while (rel.size() >= 2 && rel[0] == '.' && (rel[1] == '/' || rel[1] == '\\'))
					rel.erase(0, 2);
				for (char& c : rel)
					if (c == '/') c = '\\';

				string_path fullPath;
				IReader* reader = nullptr;

				// Try active shader path (e.g. "r3\\<file>").
				if (::Render)
				{
					strconcat(sizeof(fullPath), fullPath, ::Render->getShaderPath(), rel.c_str());
					FS.update_path(fullPath, "$game_shaders$", fullPath);
					reader = FS.r_open(fullPath);
				}
				if (!reader)
				{
					strconcat(sizeof(fullPath), fullPath, "r3\\", rel.c_str());
					FS.update_path(fullPath, "$game_shaders$", fullPath);
					reader = FS.r_open(fullPath);
				}
				if (!reader)
				{
					FS.update_path(fullPath, "$game_shaders$", rel.c_str());
					reader = FS.r_open(fullPath);
				}
				if (!reader)
					return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

				ComPtr<IDxcBlobEncoding> blob;
				const HRESULT hr = m_pUtils->CreateBlob(
					reader->pointer(),
					static_cast<UINT32>(reader->length()),
					DXC_CP_UTF8,
					&blob);
				FS.r_close(reader);

				if (FAILED(hr))
					return hr;

				*ppIncludeSource = blob.Detach();
				return S_OK;
			}
		};

		HMODULE TryLoadDxcFromWindowsSdk(std::string& outPath)
		{
			// Probe installed Windows 10/11 SDKs newest-first so developers can validate DXIL
			// without needing dxcompiler.dll copied into C:\Games\ANOMALY\bin\ yet.
			const wchar_t* sdkRoot = L"C:\\Program Files (x86)\\Windows Kits\\10\\bin\\";
			WIN32_FIND_DATAW fd{};
			HANDLE hFind = FindFirstFileW((std::wstring(sdkRoot) + L"10.*").c_str(), &fd);
			if (hFind == INVALID_HANDLE_VALUE)
				return nullptr;

			std::vector<std::wstring> versions;
			do
			{
				if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
					versions.emplace_back(fd.cFileName);
			} while (FindNextFileW(hFind, &fd));
			FindClose(hFind);

			// Reverse-lex sort picks newest SDK (e.g. 10.0.28000.0 over 10.0.22621.0).
			std::sort(versions.begin(), versions.end(), std::greater<std::wstring>());
			for (const auto& ver : versions)
			{
				const std::wstring candidate = std::wstring(sdkRoot) + ver + L"\\x64\\dxcompiler.dll";
				if (HMODULE h = LoadLibraryW(candidate.c_str()))
				{
					outPath = WideToUtf8(candidate.c_str());
					return h;
				}
			}
			return nullptr;
		}
	} // anonymous namespace

	bool InitDXC()
	{
		if (s_bInitAttempted)
			return s_pCreateInst != nullptr;
		s_bInitAttempted = true;

		// 1. Prefer dxcompiler.dll co-located next to the EXE or on PATH.
		s_hDxcDll = LoadLibraryW(L"dxcompiler.dll");
		if (s_hDxcDll)
		{
			wchar_t buf[MAX_PATH]{};
			if (GetModuleFileNameW(s_hDxcDll, buf, MAX_PATH))
				s_loadedPath = WideToUtf8(buf);
			else
				s_loadedPath = "dxcompiler.dll";
		}
		else
		{
			// 2. Fallback: Windows SDK installation (developer workstation validation).
			s_hDxcDll = TryLoadDxcFromWindowsSdk(s_loadedPath);
		}

		if (!s_hDxcDll)
		{
			Msg("~ [DXC] dxcompiler.dll not found (DX11 FXC SM 5.0 unaffected)");
			return false;
		}

		s_pCreateInst = reinterpret_cast<DxcCreateInstanceProc>(GetProcAddress(s_hDxcDll, "DxcCreateInstance"));
		if (!s_pCreateInst)
		{
			FreeLibrary(s_hDxcDll);
			s_hDxcDll = nullptr;
			s_loadedPath.clear();
			Msg("! [DXC] DxcCreateInstance export missing in dxcompiler.dll");
			return false;
		}

		Msg("* [DXC] Loaded SM 6.6 DXIL compiler: %s", s_loadedPath.c_str());
		return true;
	}

	void ShutdownDXC()
	{
		if (s_hDxcDll)
		{
			FreeLibrary(s_hDxcDll);
			s_hDxcDll = nullptr;
		}
		s_pCreateInst = nullptr;
		s_bInitAttempted = false;
		s_loadedPath.clear();
	}

	bool IsDxcAvailable()
	{
		return s_pCreateInst != nullptr || InitDXC();
	}

	const char* GetLoadedDxcPath()
	{
		return s_loadedPath.c_str();
	}

	SCompileResult CompileSourceDXIL(
		const char* sourceName,
		const char* sourceCode,
		size_t sourceLen,
		const char* entryPoint,
		const char* targetProfile,
		const SShaderDefine* defines,
		u32 defineCount)
	{
		SCompileResult out;
		out.backend = EShaderBackend::DXC_DXIL_SM66;

		if (!IsDxcAvailable())
		{
			out.errors = "dxcompiler.dll is not available";
			return out;
		}

		const auto t0 = std::chrono::steady_clock::now();

		ComPtr<IDxcUtils> pUtils;
		ComPtr<IDxcCompiler3> pCompiler;
		if (FAILED(s_pCreateInst(CLSID_DxcUtils, IID_PPV_ARGS(&pUtils))) ||
			FAILED(s_pCreateInst(CLSID_DxcCompiler, IID_PPV_ARGS(&pCompiler))))
		{
			out.errors = "DxcCreateInstance(IDxcUtils/IDxcCompiler3) failed";
			return out;
		}

		ComPtr<IDxcIncludeHandler> pInclude;
		pInclude.Attach(new CXrDxcIncludeHandler(pUtils.Get()));

		// Build DXC command line arguments.
		std::vector<std::wstring> argStorage;
		argStorage.reserve(16 + defineCount);
		argStorage.push_back(Utf8ToWide(sourceName ? sourceName : "shader.hlsl"));
		argStorage.push_back(L"-E");
		argStorage.push_back(Utf8ToWide(entryPoint ? entryPoint : "main"));
		argStorage.push_back(L"-T");
		argStorage.push_back(Utf8ToWide(targetProfile ? targetProfile : "cs_6_6"));
		argStorage.push_back(L"-HV");
		argStorage.push_back(L"2021");
		argStorage.push_back(L"-O3");
		argStorage.push_back(L"-Qstrip_debug");
		argStorage.push_back(L"-DUSE_DX12_DXIL=1");

		if (defines && defineCount > 0)
		{
			for (u32 i = 0; i < defineCount; ++i)
			{
				if (!defines[i].name || !defines[i].name[0]) continue;
				std::wstring def = L"-D";
				def += Utf8ToWide(defines[i].name);
				if (defines[i].value && defines[i].value[0])
				{
					def += L"=";
					def += Utf8ToWide(defines[i].value);
				}
				argStorage.push_back(std::move(def));
			}
		}

		std::vector<LPCWSTR> args;
		args.reserve(argStorage.size());
		for (const auto& s : argStorage)
			args.push_back(s.c_str());

		DxcBuffer srcBuf{};
		srcBuf.Ptr = sourceCode;
		srcBuf.Size = sourceLen;
		srcBuf.Encoding = DXC_CP_UTF8;

		ComPtr<IDxcResult> pResult;
		const HRESULT hrCompile = pCompiler->Compile(
			&srcBuf,
			args.data(),
			static_cast<UINT32>(args.size()),
			pInclude.Get(),
			IID_PPV_ARGS(&pResult));

		if (FAILED(hrCompile) || !pResult)
		{
			out.errors = "IDxcCompiler3::Compile failed";
			return out;
		}

		ComPtr<IDxcBlobUtf8> pErrors;
		if (SUCCEEDED(pResult->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&pErrors), nullptr)) &&
			pErrors && pErrors->GetStringLength() > 0)
		{
			out.errors.assign(pErrors->GetStringPointer(), pErrors->GetStringLength());
		}

		HRESULT hrStatus = E_FAIL;
		pResult->GetStatus(&hrStatus);
		if (SUCCEEDED(hrStatus))
		{
			ComPtr<IDxcBlob> pObject;
			if (SUCCEEDED(pResult->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&pObject), nullptr)) &&
				pObject && pObject->GetBufferSize() > 0)
			{
				const u8* ptr = static_cast<const u8*>(pObject->GetBufferPointer());
				out.bytecode.assign(ptr, ptr + pObject->GetBufferSize());
				out.success = true;
			}
		}

		const auto t1 = std::chrono::steady_clock::now();
		out.compileMs = std::chrono::duration<float, std::milli>(t1 - t0).count();
		return out;
	}

	SCompileResult CompileFileDXIL(
		const char* relativeShaderPath,
		const char* entryPoint,
		const char* targetProfile,
		const SShaderDefine* defines,
		u32 defineCount)
	{
		SCompileResult out;
		out.backend = EShaderBackend::DXC_DXIL_SM66;

		if (!relativeShaderPath || !relativeShaderPath[0])
		{
			out.errors = "empty shader path";
			return out;
		}

		string_path fullPath;
		IReader* reader = nullptr;
		if (::Render)
		{
			strconcat(sizeof(fullPath), fullPath, ::Render->getShaderPath(), relativeShaderPath);
			FS.update_path(fullPath, "$game_shaders$", fullPath);
			reader = FS.r_open(fullPath);
		}
		if (!reader)
		{
			strconcat(sizeof(fullPath), fullPath, "r3\\", relativeShaderPath);
			FS.update_path(fullPath, "$game_shaders$", fullPath);
			reader = FS.r_open(fullPath);
		}
		if (!reader)
		{
			out.errors = std::string("shader file not found: ") + relativeShaderPath;
			return out;
		}

		const char* src = static_cast<const char*>(reader->pointer());
		const size_t len = static_cast<size_t>(reader->length());
		out = CompileSourceDXIL(relativeShaderPath, src, len, entryPoint, targetProfile, defines, defineCount);
		FS.r_close(reader);
		return out;
	}

	void RunValidationSuite()
	{
		if (!InitDXC())
		{
			Msg("! [DXC] Validation aborted: dxcompiler.dll unavailable");
			return;
		}

		Msg("* [DXC] Running SM 6.6 DXIL Dual-Compiler Readiness Suite (%s)", GetLoadedDxcPath());

		struct TestCase
		{
			const char* file;
			const char* entry;
			const char* profile;
		};

		const TestCase nativeFiles[] = {
			{ "native_grass_cull.cs",   "CSCullGrass",    "cs_6_6" },
			{ "native_meshlet_cull.cs", "CSCullMeshlets", "cs_6_6" },
			{ "native_hiz_build.cs",    "main",           "cs_6_6" },
			{ "froxel_inject.cs",       "main",           "cs_6_6" },
			{ "froxel_integrate.cs",    "main",           "cs_6_6" },
			{ "froxel_light.cs",        "main",           "cs_6_6" },
		};

		u32 passed = 0;
		u32 total = 0;
		for (const auto& tc : nativeFiles)
		{
			++total;
			const SCompileResult res = CompileFileDXIL(tc.file, tc.entry, tc.profile);
			if (res.success)
			{
				++passed;
				Msg("* [DXC] PASS  %-26s (%s) -> %6u bytes DXIL in %.2f ms",
					tc.file, tc.profile, u32(res.bytecode.size()), res.compileMs);
			}
			else
			{
				Msg("! [DXC] FAIL  %-26s (%s): %s",
					tc.file, tc.profile, res.errors.c_str());
			}
		}

		// Built-in SM 6.6 Bindless ResourceDescriptorHeap + Mesh Shader (ms_6_6) smoke test.
		static const char kMeshShaderSmoke[] = R"(
struct SVertexOut
{
	float4 pos : SV_Position;
	float2 uv  : TEXCOORD0;
};
struct SMeshlet
{
	uint vertOffset;
	uint primOffset;
	uint vertCount;
	uint primCount;
};
struct SRootConstants
{
	uint meshletBufIdx;
	uint vertexBufIdx;
	uint primBufIdx;
	uint pad;
};
ConstantBuffer<SRootConstants> g_Root : register(b0);

[numthreads(64, 1, 1)]
[outputtopology("triangle")]
void main(
	uint gtid : SV_GroupThreadID,
	uint gid  : SV_GroupID,
	out vertices SVertexOut outVerts[64],
	out indices  uint3      outTris[128])
{
	StructuredBuffer<SMeshlet> meshlets = ResourceDescriptorHeap[g_Root.meshletBufIdx];
	SMeshlet m = meshlets[gid];
	SetMeshOutputCounts(m.vertCount, m.primCount);
	if (gtid < m.vertCount)
	{
		StructuredBuffer<float4> verts = ResourceDescriptorHeap[g_Root.vertexBufIdx];
		outVerts[gtid].pos = verts[m.vertOffset + gtid];
		outVerts[gtid].uv  = float2(0.0f, 0.0f);
	}
	if (gtid < m.primCount)
	{
		StructuredBuffer<uint3> tris = ResourceDescriptorHeap[g_Root.primBufIdx];
		outTris[gtid] = tris[m.primOffset + gtid];
	}
}
)";
		++total;
		const SCompileResult meshRes = CompileSourceDXIL(
			"dx12_bindless_meshlet_smoke.ms.hlsl",
			kMeshShaderSmoke,
			sizeof(kMeshShaderSmoke) - 1,
			"main",
			"ms_6_6");
		if (meshRes.success)
		{
			++passed;
			Msg("* [DXC] PASS  %-26s (ms_6_6) -> %6u bytes DXIL in %.2f ms (SM 6.6 Bindless + Mesh Shader OK)",
				"dx12_bindless_meshlet", u32(meshRes.bytecode.size()), meshRes.compileMs);
		}
		else
		{
			Msg("! [DXC] FAIL  dx12_bindless_meshlet (ms_6_6): %s", meshRes.errors.c_str());
		}

		Msg("* [DXC] Validation summary: %u / %u passed (FXC SM 5.0 DXBC mod compat + DXC SM 6.6 DXIL native ready)",
			passed, total);
	}
}

#endif // USE_DX11 || USE_DX12
