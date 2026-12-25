#include "stdafx.h"
#include "dx12_pso_cache.h"
#include "dx12_device.h"

#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace
{
	// DXBC uses a modified MD5 hash over bytes [20..size-1] stored at bytes [4..19].
	// Used to keep patched SM 5.0 DXBC containers valid when remapping DX11 PS input registers for DX12.
	inline uint32_t RotL32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32u - n)); }

	void DxbcMd5Block(uint32_t h[4], const uint32_t m[16])
	{
		static const uint32_t k[64] = {
			0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
			0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
			0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
			0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
			0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
			0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
			0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
			0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
		};
		static const uint32_t s[64] = {
			7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
			5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
			4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
			6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
		};
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
		for (uint32_t i = 0; i < 64; ++i)
		{
			uint32_t f = 0, g = 0;
			if (i < 16)      { f = (b & c) | ((~b) & d); g = i; }
			else if (i < 32) { f = (d & b) | ((~d) & c); g = (5u * i + 1u) & 15u; }
			else if (i < 48) { f = b ^ c ^ d;            g = (3u * i + 5u) & 15u; }
			else             { f = c ^ (b | (~d));       g = (7u * i) & 15u; }
			const uint32_t tmp = d;
			d = c;
			c = b;
			b = b + RotL32(a + f + k[i] + m[g], s[i]);
			a = tmp;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	}

	void ComputeDxbcChecksum(const uint8_t* data, size_t size, uint32_t outHash[4])
	{
		outHash[0] = 0x67452301u;
		outHash[1] = 0xefcdab89u;
		outHash[2] = 0x98badcfeu;
		outHash[3] = 0x10325476u;
		if (!data || size <= 20)
			return;

		const uint8_t* payload = data + 20;
		const uint32_t payloadLen = static_cast<uint32_t>(size - 20);
		const uint32_t numFullBlocks = payloadLen / 64u;
		for (uint32_t b = 0; b < numFullBlocks; ++b)
		{
			uint32_t block[16];
			memcpy(block, payload + b * 64u, 64);
			DxbcMd5Block(outHash, block);
		}

		const uint32_t rem = payloadLen & 63u;
		const uint32_t bitLen = payloadLen << 3;
		const uint32_t w15 = (bitLen >> 2) | 1u;
		if (rem >= 56u)
		{
			uint8_t tail[64]{};
			memcpy(tail, payload + numFullBlocks * 64u, rem);
			tail[rem] = 0x80u;
			uint32_t block[16];
			memcpy(block, tail, 64);
			DxbcMd5Block(outHash, block);
			uint32_t finalBlock[16]{};
			finalBlock[0] = bitLen;
			finalBlock[15] = w15;
			DxbcMd5Block(outHash, finalBlock);
		}
		else
		{
			// DXBC's modified MD5 places bitLen in word 0, shifts the remaining bytes to byte offset 4,
			// appends 0x80 at (4 + rem), and stores ((payloadLen << 1) | 1) in word 15.
			uint8_t tail[64]{};
			memcpy(tail, &bitLen, 4);
			if (rem > 0)
				memcpy(tail + 4, payload + numFullBlocks * 64u, rem);
			tail[4 + rem] = 0x80u;
			uint32_t finalBlock[16];
			memcpy(finalBlock, tail, 64);
			finalBlock[15] = w15;
			DxbcMd5Block(outHash, finalBlock);
		}
	}

	// Remap SM 5.0 DXBC Pixel Shader input registers (v#) to match upstream VS/GS/DS output registers.
	// DX11 links VS->PS by semantic name across mismatched register slots; DX12 requires exact hardware register parity (ID=660).
	bool RemapDxbcPsInputRegisters(const D3D12_SHADER_BYTECODE& upstreamBc, const D3D12_SHADER_BYTECODE& psBc, std::vector<uint8_t>& outPatchedPs)
	{
		if (!upstreamBc.pShaderBytecode || upstreamBc.BytecodeLength < 32 ||
			!psBc.pShaderBytecode || psBc.BytecodeLength < 32)
			return false;

		const uint8_t* psBytes = static_cast<const uint8_t*>(psBc.pShaderBytecode);
		if (memcmp(psBytes, "DXBC", 4) != 0)
			return false;

		ComPtr<ID3D12ShaderReflection> upRefl, psRefl;
		if (FAILED(D3DReflect(upstreamBc.pShaderBytecode, upstreamBc.BytecodeLength, IID_PPV_ARGS(&upRefl))) || !upRefl ||
			FAILED(D3DReflect(psBc.pShaderBytecode, psBc.BytecodeLength, IID_PPV_ARGS(&psRefl))) || !psRefl)
			return false;

		D3D12_SHADER_DESC upSd{}, psSd{};
		if (FAILED(upRefl->GetDesc(&upSd)) || FAILED(psRefl->GetDesc(&psSd)) || psSd.InputParameters == 0)
			return false;

		std::vector<D3D12_SIGNATURE_PARAMETER_DESC> upOuts;
		upOuts.reserve(upSd.OutputParameters);
		for (UINT i = 0; i < upSd.OutputParameters; ++i)
		{
			D3D12_SIGNATURE_PARAMETER_DESC d{};
			if (SUCCEEDED(upRefl->GetOutputParameterDesc(i, &d)) && d.SemanticName)
				upOuts.push_back(d);
		}

		constexpr uint32_t kMaxRegs = 32;
		std::array<uint32_t, kMaxRegs> regMap;
		std::array<int32_t, kMaxRegs> semIdxOverride;
		for (uint32_t i = 0; i < kMaxRegs; ++i)
		{
			regMap[i] = i;
			semIdxOverride[i] = -1;
		}

		bool needsRemap = false;
		std::array<bool, kMaxRegs> usedTargetReg{};
		std::array<uint32_t, kMaxRegs> psInSemIdx{};
		std::vector<uint32_t> unmatchedPsRegs;
		for (UINT i = 0; i < psSd.InputParameters; ++i)
		{
			D3D12_SIGNATURE_PARAMETER_DESC pd{};
			if (FAILED(psRefl->GetInputParameterDesc(i, &pd)) || !pd.SemanticName)
				continue;
			if (pd.Register >= kMaxRegs)
				continue;
			psInSemIdx[pd.Register] = pd.SemanticIndex;
			// Skip pixel-stage system-generated values not emitted by upstream stage
			if (pd.SystemValueType == D3D_NAME_IS_FRONT_FACE ||
				pd.SystemValueType == D3D_NAME_SAMPLE_INDEX ||
				pd.SystemValueType == D3D_NAME_COVERAGE ||
				pd.SystemValueType == D3D_NAME_INNER_COVERAGE)
				continue;

			bool matched = false;
			for (const auto& uo : upOuts)
			{
				const bool nameMatch = (_stricmp(uo.SemanticName, pd.SemanticName) == 0 && uo.SemanticIndex == pd.SemanticIndex);
				const bool posMatch = (pd.SystemValueType == D3D_NAME_POSITION && uo.SystemValueType == D3D_NAME_POSITION);
				if ((nameMatch || posMatch) && uo.Register < kMaxRegs)
				{
					matched = true;
					usedTargetReg[uo.Register] = true;
					if (pd.Register != uo.Register)
					{
						regMap[pd.Register] = uo.Register;
						needsRemap = true;
					}
					break;
				}
			}
			if (!matched)
				unmatchedPsRegs.push_back(pd.Register);
		}

		// Mod shaders occasionally skip a semantic index (e.g. VS outputs TEXCOORD0..4 while PS declares
		// TEXCOORD0,1,3,4,5). Redirect unmatched PS registers to an unused upstream output register AND
		// update their ISGN SemanticIndex so D3D12 VS->PS signature linkage matches cleanly.
		for (uint32_t psReg : unmatchedPsRegs)
		{
			bool foundCompatibleUp = false;
			uint32_t upSemIdx = 0;
			for (const auto& uo : upOuts)
			{
				if (uo.Register == psReg && uo.SystemValueType == D3D_NAME_UNDEFINED)
				{
					foundCompatibleUp = true;
					upSemIdx = uo.SemanticIndex;
					break;
				}
			}
			if (usedTargetReg[psReg] || !foundCompatibleUp)
			{
				uint32_t fallbackReg = UINT32_MAX;
				int32_t fallbackSemIdx = -1;
				for (const auto& uo : upOuts)
				{
					if (uo.Register < kMaxRegs && !usedTargetReg[uo.Register] && uo.SystemValueType == D3D_NAME_UNDEFINED)
					{
						fallbackReg = uo.Register;
						fallbackSemIdx = static_cast<int32_t>(uo.SemanticIndex);
						break;
					}
				}
				if (fallbackReg == UINT32_MAX)
				{
					for (uint32_t r = 0; r < kMaxRegs; ++r)
					{
						if (!usedTargetReg[r])
						{
							fallbackReg = r;
							break;
						}
					}
				}
				if (fallbackReg < kMaxRegs)
				{
					usedTargetReg[fallbackReg] = true;
					if (regMap[psReg] != fallbackReg || fallbackSemIdx >= 0)
					{
						regMap[psReg] = fallbackReg;
						semIdxOverride[psReg] = fallbackSemIdx;
						needsRemap = true;
					}
				}
			}
			else
			{
				usedTargetReg[psReg] = true;
				if (upSemIdx != psInSemIdx[psReg])
				{
					semIdxOverride[psReg] = static_cast<int32_t>(upSemIdx);
					needsRemap = true;
				}
			}
		}

		if (!needsRemap)
			return false;

		// Self-verify checksum algorithm on unmodified DXBC before touching bytes
		uint32_t origHash[4]{}, checkHash[4]{};
		memcpy(origHash, psBytes + 4, 16);
		ComputeDxbcChecksum(psBytes, psBc.BytecodeLength, checkHash);
		if (memcmp(origHash, checkHash, 16) != 0)
		{
			Msg("! [DX12-REMAP] DXBC checksum self-check failed (len=%zu orig=%08X%08X%08X%08X calc=%08X%08X%08X%08X)",
				psBc.BytecodeLength,
				origHash[0], origHash[1], origHash[2], origHash[3],
				checkHash[0], checkHash[1], checkHash[2], checkHash[3]);
			return false;
		}

		outPatchedPs.assign(psBytes, psBytes + psBc.BytecodeLength);
		uint8_t* base = outPatchedPs.data();
		const size_t totalSize = outPatchedPs.size();

		uint32_t chunkCount = 0;
		memcpy(&chunkCount, base + 28, 4);
		if (32 + size_t(chunkCount) * 4 > totalSize)
			return false;

		auto parseAndPatchOperand = [&](uint32_t* tokens, uint32_t& pos, uint32_t end, auto& selfRef) -> bool
		{
			if (pos >= end)
				return false;
			const uint32_t opToken = tokens[pos++];
			const uint32_t numComp = opToken & 0x3u;
			const uint32_t opType = (opToken >> 12) & 0xFFu;
			const uint32_t indexDim = (opToken >> 20) & 0x3u;
			uint32_t ext = opToken;
			while ((ext & 0x80000000u) != 0)
			{
				if (pos >= end) return false;
				ext = tokens[pos++];
			}
			// Immediate32 / Immediate64 payloads
			if (opType == 4u) // D3D10_SB_OPERAND_TYPE_IMMEDIATE32
			{
				const uint32_t n = (numComp == 1u) ? 1u : (numComp == 2u ? 4u : 0u);
				if (pos + n > end) return false;
				pos += n;
				return true;
			}
			if (opType == 5u) // D3D10_SB_OPERAND_TYPE_IMMEDIATE64
			{
				const uint32_t n = (numComp == 1u) ? 2u : (numComp == 2u ? 8u : 0u);
				if (pos + n > end) return false;
				pos += n;
				return true;
			}
			for (uint32_t d = 0; d < indexDim; ++d)
			{
				const uint32_t rep = (opToken >> (22u + d * 3u)) & 0x7u;
				if (rep == 0u) // IMMEDIATE32
				{
					if (pos >= end) return false;
					if (opType == 1u && d == 0u && tokens[pos] < kMaxRegs) // D3D10_SB_OPERAND_TYPE_INPUT
						tokens[pos] = regMap[tokens[pos]];
					++pos;
				}
				else if (rep == 1u) // IMMEDIATE64
				{
					if (pos + 2u > end) return false;
					pos += 2u;
				}
				else if (rep == 2u) // RELATIVE
				{
					if (!selfRef(tokens, pos, end, selfRef)) return false;
				}
				else if (rep == 3u) // IMMEDIATE32_PLUS_RELATIVE
				{
					if (pos >= end) return false;
					if (opType == 1u && d == 0u && tokens[pos] < kMaxRegs)
						tokens[pos] = regMap[tokens[pos]];
					++pos;
					if (!selfRef(tokens, pos, end, selfRef)) return false;
				}
				else if (rep == 4u) // IMMEDIATE64_PLUS_RELATIVE
				{
					if (pos + 2u > end) return false;
					pos += 2u;
					if (!selfRef(tokens, pos, end, selfRef)) return false;
				}
			}
			return true;
		};

		bool patchedSig = false, patchedCode = false;
		for (uint32_t ci = 0; ci < chunkCount; ++ci)
		{
			uint32_t off = 0;
			memcpy(&off, base + 32 + ci * 4, 4);
			if (off + 8 > totalSize)
				continue;
			uint32_t fourcc = 0, chunkSz = 0;
			memcpy(&fourcc, base + off, 4);
			memcpy(&chunkSz, base + off + 4, 4);
			if (off + 8 + chunkSz > totalSize)
				continue;
			uint8_t* cdata = base + off + 8;

			// ISGN ('ISGN' = 0x4E475349) or ISG1 ('ISG1' = 0x31475349)
			if ((fourcc == 0x4E475349u || fourcc == 0x31475349u) && chunkSz >= 8)
			{
				const bool isV1 = (fourcc == 0x31475349u);
				const size_t elemSz = isV1 ? 32u : 24u;
				const size_t regOff = isV1 ? 20u : 16u;
				uint32_t elemCount = 0;
				memcpy(&elemCount, cdata, 4);
				if (8u + size_t(elemCount) * elemSz <= chunkSz)
				{
					for (uint32_t e = 0; e < elemCount; ++e)
					{
						const size_t elemBase = 8u + e * elemSz;
						uint32_t reg = 0;
						memcpy(&reg, cdata + elemBase + regOff, 4);
						if (reg < kMaxRegs)
						{
							if (semIdxOverride[reg] >= 0)
							{
								const uint32_t newSemIdx = static_cast<uint32_t>(semIdxOverride[reg]);
								// ISGN: SemanticIndex at +4; ISG1: Stream at +0, Name at +4, SemanticIndex at +8
								const size_t semOff = isV1 ? 8u : 4u;
								memcpy(cdata + elemBase + semOff, &newSemIdx, 4);
							}
							if (regMap[reg] != reg)
							{
								reg = regMap[reg];
								memcpy(cdata + elemBase + regOff, &reg, 4);
							}
						}
					}
					patchedSig = true;
				}
			}
			// SHEX ('SHEX' = 0x58454853) or SHDR ('SHDR' = 0x52444853)
			else if ((fourcc == 0x58454853u || fourcc == 0x52444853u) && chunkSz >= 8)
			{
				uint32_t* tokens = reinterpret_cast<uint32_t*>(cdata);
				const uint32_t dwordCount = chunkSz / 4u;
				uint32_t i = 2u;
				while (i < dwordCount)
				{
					const uint32_t tok = tokens[i];
					const uint32_t op = tok & 0x7FFu;
					if (op == 11u) // D3D10_SB_OPCODE_CUSTOMDATA
					{
						if (i + 1u >= dwordCount) break;
						const uint32_t cLen = tokens[i + 1u];
						if (cLen < 2u || i + cLen > dwordCount) break;
						i += cLen;
						continue;
					}
					const uint32_t instLen = (tok >> 24) & 0x7Fu;
					if (instLen == 0u || i + instLen > dwordCount)
						break;
					const uint32_t instEnd = i + instLen;

					// Input declarations: DCL_INPUT(0x5F), DCL_INPUT_SGV(0x60), DCL_INPUT_SIV(0x61),
					// DCL_INPUT_PS(0x62), DCL_INPUT_PS_SGV(0x63), DCL_INPUT_PS_SIV(0x64)
					const bool isInputDcl = (op >= 0x5Fu && op <= 0x64u);
					const bool isOtherDcl =
						(op >= 0x58u && op <= 0x6Bu && !isInputDcl) ||
						(op >= 0x8Eu && op <= 0xA6u) ||
						(op == 0x71u || op == 0x72u || op == 0x73u); // HS/DS/CS/GS dcls

					if (!isOtherDcl)
					{
						uint32_t pos = i + 1u;
						uint32_t ext = tok;
						while ((ext & 0x80000000u) != 0 && pos < instEnd)
							ext = tokens[pos++];

						if (isInputDcl)
						{
							// Single input operand (followed optionally by 1-dword system value name for SGV/SIV)
							parseAndPatchOperand(tokens, pos, instEnd, parseAndPatchOperand);
						}
						else
						{
							while (pos < instEnd)
							{
								if (!parseAndPatchOperand(tokens, pos, instEnd, parseAndPatchOperand))
									break;
							}
						}
					}
					i = instEnd;
				}
				patchedCode = true;
			}
		}

		if (!patchedSig || !patchedCode)
		{
			outPatchedPs.clear();
			return false;
		}

		uint32_t newHash[4]{};
		ComputeDxbcChecksum(base, totalSize, newHash);
		memcpy(base + 4, newHash, 16);
		return true;
	}
}

namespace xrDX12
{
	CDx12PsoCache& CDx12PsoCache::Instance()
	{
		static CDx12PsoCache s_instance;
		return s_instance;
	}

	uint64_t CDx12PsoCache::HashBytes(const void* data, size_t size)
	{
		const uint8_t* p = static_cast<const uint8_t*>(data);
		uint64_t h = 14695981039346656037ull;
		for (size_t i = 0; i < size; ++i)
		{
			h ^= p[i];
			h *= 1099511628211ull;
		}
		return h;
	}

	size_t CDx12PsoCache::SGraphicsKeyHash::operator()(const SGraphicsPsoKey& k) const
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
		mix(k.vsHash);
		mix(k.psHash);
		mix(k.gsHash);
		mix(k.hsHash);
		mix(k.dsHash);
		mix(k.inputLayoutHash);
		mix(k.renderStateHash);
		mix(k.rootSigKind);
		return static_cast<size_t>(h);
	}

	size_t CDx12PsoCache::SComputeKeyHash::operator()(const SComputePsoKey& k) const
	{
		return static_cast<size_t>(k.csHash ^ (k.usesBindlessRootSig ? 0x9E3779B97F4A7C15ull : 0ull));
	}

	size_t CDx12PsoCache::SMeshKeyHash::operator()(const SMeshShaderPsoKey& k) const
	{
		uint64_t h = 14695981039346656037ull;
		auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
		mix(k.asHash);
		mix(k.msHash);
		mix(k.psHash);
		mix(k.renderStateHash);
		return static_cast<size_t>(h);
	}

	bool CDx12PsoCache::CreateRootSignatures(bool supportsSm66Bindless)
	{
		// ---------------------------------------------------------------------
		// 1. UI / 2D Root Signature (b0 Root CBV + 1 SRV t0 + 1 Sampler s0)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 srvRange{};
			srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			srvRange.NumDescriptors = 1;
			srvRange.BaseShaderRegister = 0;
			srvRange.RegisterSpace = 0;
			srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
			srvRange.OffsetInDescriptorsFromTableStart = 0;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 1;
			smpRange.BaseShaderRegister = 0;
			smpRange.RegisterSpace = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;
			smpRange.OffsetInDescriptorsFromTableStart = 0;

			D3D12_ROOT_PARAMETER1 params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[0].Descriptor.ShaderRegister = 0;
			params[0].Descriptor.RegisterSpace = 0;
			params[0].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[1].DescriptorTable.NumDescriptorRanges = 1;
			params[1].DescriptorTable.pDescriptorRanges = &srvRange;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[2].DescriptorTable.NumDescriptorRanges = 1;
			params[2].DescriptorTable.pDescriptorRanges = &smpRange;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 3;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize UI RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_uiRootSig));
			if (FAILED(hr))
				return false;
			m_uiRootSig->SetName(L"xrDX12_RootSig_UI");
		}

		// ---------------------------------------------------------------------
		// 2. Root Signature A — Mod-Compatibility Graphics (FXC SM 5.0 DXBC)
		//    Direct Root CBVs for hot VS/PS b0 & b1 (ZERO descriptor heap cost!)
		//    plus descriptor tables for secondary CBVs, SRVs, and Samplers.
		//    Param 0, 1   : VS Root CBV b0, b1
		//    Param 2      : VS CBV table (b2..b13, 12 descriptors)
		//    Param 3, 4   : PS Root CBV b0, b1
		//    Param 5      : PS CBV table (b2..b13, 12 descriptors)
		//    Param 6..8   : GS, HS, DS CBV tables (b0..b13)
		//    Param 9..12  : PS (t0..t31), VS (t0..t15), GS (t0..t15), DS (t0..t15) SRVs
		//    Param 13..16 : PS, VS, GS, DS Samplers (s0..s15)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 cbvHiRange{};
			cbvHiRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvHiRange.NumDescriptors = 12; // b2..b13
			cbvHiRange.BaseShaderRegister = 2;
			cbvHiRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 cbvRange{};
			cbvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvRange.NumDescriptors = 14; // b0..b13
			cbvRange.BaseShaderRegister = 0;
			cbvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 psSrvRange{};
			psSrvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			psSrvRange.NumDescriptors = 128; // t0..t127 (full DX11 Shader Bus / ps-texture-slots parity)
			psSrvRange.BaseShaderRegister = 0;
			psSrvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 stageSrvRange{};
			stageSrvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			stageSrvRange.NumDescriptors = 16; // t0..t15
			stageSrvRange.BaseShaderRegister = 0;
			stageSrvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 16; // s0..s15
			smpRange.BaseShaderRegister = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_ROOT_PARAMETER1 params[17]{};
			auto setRootCbv = [&](int idx, UINT reg, D3D12_SHADER_VISIBILITY vis)
			{
				params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
				params[idx].Descriptor.ShaderRegister = reg;
				params[idx].Descriptor.RegisterSpace = 0;
				params[idx].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
				params[idx].ShaderVisibility = vis;
			};
			auto setTable = [&](int idx, const D3D12_DESCRIPTOR_RANGE1* range, D3D12_SHADER_VISIBILITY vis)
			{
				params[idx].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
				params[idx].DescriptorTable = { 1, range };
				params[idx].ShaderVisibility = vis;
			};

			setRootCbv(0, 0, D3D12_SHADER_VISIBILITY_VERTEX);
			setRootCbv(1, 1, D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(2,  &cbvHiRange,    D3D12_SHADER_VISIBILITY_VERTEX);
			setRootCbv(3, 0, D3D12_SHADER_VISIBILITY_PIXEL);
			setRootCbv(4, 1, D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(5,  &cbvHiRange,    D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(6,  &cbvRange,      D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(7,  &cbvRange,      D3D12_SHADER_VISIBILITY_HULL);
			setTable(8,  &cbvRange,      D3D12_SHADER_VISIBILITY_DOMAIN);
			setTable(9,  &psSrvRange,    D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(10, &stageSrvRange, D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(11, &stageSrvRange, D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(12, &stageSrvRange, D3D12_SHADER_VISIBILITY_DOMAIN);
			setTable(13, &smpRange,      D3D12_SHADER_VISIBILITY_PIXEL);
			setTable(14, &smpRange,      D3D12_SHADER_VISIBILITY_VERTEX);
			setTable(15, &smpRange,      D3D12_SHADER_VISIBILITY_GEOMETRY);
			setTable(16, &smpRange,      D3D12_SHADER_VISIBILITY_DOMAIN);

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 17;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize ModCompat RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_modCompatRootSig));
			if (FAILED(hr))
				return false;
			m_modCompatRootSig->SetName(L"xrDX12_RootSig_ModCompat");
		}

		// ---------------------------------------------------------------------
		// 2b. Root Signature A-Compute — Mod-Compatibility Compute (FXC SM 5.0)
		//     Param 0: CBV (b0..b13), Param 1: SRV (t0..t31),
		//     Param 2: Sampler (s0..s15), Param 3: UAV (u0..u7)
		// ---------------------------------------------------------------------
		{
			D3D12_DESCRIPTOR_RANGE1 cbvRange{};
			cbvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
			cbvRange.NumDescriptors = 14;
			cbvRange.BaseShaderRegister = 0;
			cbvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 srvRange{};
			srvRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			srvRange.NumDescriptors = 128; // t0..t127
			srvRange.BaseShaderRegister = 0;
			srvRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 smpRange{};
			smpRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
			smpRange.NumDescriptors = 16;
			smpRange.BaseShaderRegister = 0;
			smpRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_DESCRIPTOR_RANGE1 uavRange{};
			uavRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
			uavRange.NumDescriptors = 8;
			uavRange.BaseShaderRegister = 0;
			uavRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

			D3D12_ROOT_PARAMETER1 params[4]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[0].DescriptorTable = { 1, &cbvRange };
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[1].DescriptorTable = { 1, &srvRange };
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[2].DescriptorTable = { 1, &smpRange };
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[3].DescriptorTable = { 1, &uavRange };
			params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 4;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (FAILED(hr))
			{
				Msg("! [DX12] Failed to serialize ModCompatCompute RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
				return false;
			}
			hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_modCompatComputeRootSig));
			if (FAILED(hr))
				return false;
			m_modCompatComputeRootSig->SetName(L"xrDX12_RootSig_ModCompatCompute");
		}

		// ---------------------------------------------------------------------
		// 3. Root Signature B — Native SM 6.6 Bindless & Mesh-Shader (DXC DXIL)
		// ---------------------------------------------------------------------
		if (supportsSm66Bindless)
		{
			D3D12_ROOT_PARAMETER1 params[3]{};
			params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
			params[0].Constants.ShaderRegister = 0; // b0: 16 bindless descriptor indices
			params[0].Constants.RegisterSpace = 0;
			params[0].Constants.Num32BitValues = 16;
			params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[1].Descriptor.ShaderRegister = 1; // b1: per-frame/view CB
			params[1].Descriptor.RegisterSpace = 0;
			params[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[2].Descriptor.ShaderRegister = 2; // b2: per-pass CB
			params[2].Descriptor.RegisterSpace = 0;
			params[2].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

			D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{};
			rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
			rsDesc.Desc_1_1.NumParameters = 3;
			rsDesc.Desc_1_1.pParameters = params;
			rsDesc.Desc_1_1.Flags =
				D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
				D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

			ComPtr<ID3DBlob> sigBlob, errBlob;
			HRESULT hr = D3D12SerializeVersionedRootSignature(&rsDesc, &sigBlob, &errBlob);
			if (SUCCEEDED(hr))
			{
				hr = m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(), IID_PPV_ARGS(&m_bindlessRootSig));
				if (SUCCEEDED(hr))
					m_bindlessRootSig->SetName(L"xrDX12_RootSig_BindlessSM66");
			}
			else
			{
				Msg("! [DX12] Failed to serialize Bindless RootSignature: %s",
					errBlob ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown");
			}
		}

		return true;
	}

	bool CDx12PsoCache::Init(ID3D12Device* device, bool supportsSm66Bindless, const char* pipelineLibraryCachePath)
	{
		if (!device)
			return false;

		Shutdown();
		m_device = device;
		m_cachePath = pipelineLibraryCachePath ? pipelineLibraryCachePath : "";

		if (!CreateRootSignatures(supportsSm66Bindless))
			return false;

		// Load optional ID3D12PipelineLibrary1 disk blob
		ComPtr<ID3D12Device1> device1;
		if (SUCCEEDED(m_device->QueryInterface(IID_PPV_ARGS(&device1))))
		{
			if (!m_cachePath.empty())
			{
				FILE* f = nullptr;
				if (fopen_s(&f, m_cachePath.c_str(), "rb") == 0 && f)
				{
					fseek(f, 0, SEEK_END);
					const long sz = ftell(f);
					fseek(f, 0, SEEK_SET);
					if (sz > 0 && sz < (128 * 1024 * 1024))
					{
						m_loadedLibBlob.resize(static_cast<size_t>(sz));
						if (fread(m_loadedLibBlob.data(), 1, m_loadedLibBlob.size(), f) != m_loadedLibBlob.size())
							m_loadedLibBlob.clear();
					}
					fclose(f);
				}
			}

			HRESULT hr = E_FAIL;
			if (!m_loadedLibBlob.empty())
			{
				hr = device1->CreatePipelineLibrary(m_loadedLibBlob.data(), m_loadedLibBlob.size(), IID_PPV_ARGS(&m_pipelineLib));
				if (FAILED(hr))
				{
					// Driver/GPU version changed -> discard stale disk blob and create fresh library
					m_loadedLibBlob.clear();
				}
			}

			if (!m_pipelineLib)
				device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&m_pipelineLib));
		}
		LoadRecipes();

		Msg("* [DX12] PSO Cache initialized (UI + ModCompat + BindlessSM66=%d, PipelineLibrary=%d)",
			m_bindlessRootSig ? 1 : 0, m_pipelineLib ? 1 : 0);
		return true;
	}

	void CDx12PsoCache::SaveLibraryToDisk()
	{
		std::vector<uint8_t> blob;
		std::string cachePath;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			SaveRecipes();
			if (!m_libDirty || m_cachePath.empty())
				return;
			cachePath = m_cachePath;
		}

		{
			std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
			if (!m_pipelineLib || !m_libDirty)
				return;

			const SIZE_T sz = m_pipelineLib->GetSerializedSize();
			if (sz == 0)
				return;

			blob.resize(sz);
			if (FAILED(m_pipelineLib->Serialize(blob.data(), blob.size())))
				return;
		}

		// Ensure parent directory exists
		const size_t slash = cachePath.find_last_of("\\/");
		if (slash != std::string::npos)
		{
			std::string dir = cachePath.substr(0, slash);
			CreateDirectoryA(dir.c_str(), nullptr);
		}

		FILE* f = nullptr;
		if (fopen_s(&f, cachePath.c_str(), "wb") == 0 && f)
		{
			fwrite(blob.data(), 1, blob.size(), f);
			fclose(f);
			m_libDirty = false;
		}
	}

	void CDx12PsoCache::Shutdown()
	{
		while (m_backgroundBuilds)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		SaveLibraryToDisk();

		std::lock_guard<std::mutex> lock(m_mutex);
		std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
		m_graphicsPsos.clear();
		m_computePsos.clear();
		m_meshPsos.clear();
		m_graphicsRecipes.clear();
		m_pipelineLib.Reset();
		m_loadedLibBlob.clear();
		m_uiRootSig.Reset();
		m_bindlessRootSig.Reset();
		m_modCompatComputeRootSig.Reset();
		m_modCompatRootSig.Reset();
		m_device = nullptr;
		m_graphicsPsoCount = 0;
		m_computePsoCount = 0;
		m_meshPsoCount = 0;
		m_libDirty = false;
	}

	static constexpr uint32_t kRecipeVersion = 2; // bump when a PSO key is hashed differently

	void CDx12PsoCache::LoadRecipes()
	{
		FILE* f = nullptr;
		if (m_cachePath.empty() || fopen_s(&f, (m_cachePath + ".recipes").c_str(), "rb") != 0 || !f)
			return;
		uint32_t head[3]{}; // version, recipe size, count
		if (fread(head, sizeof(head), 1, f) == 1 && head[0] == kRecipeVersion && head[1] == sizeof(SGraphicsRecipe))
		{
			SGraphicsRecipe r;
			for (uint32_t i = 0; i < head[2] && fread(&r, sizeof(r), 1, f) == 1; ++i)
				m_graphicsRecipes.emplace(r.key, r);
		}
		fclose(f);
	}

	void CDx12PsoCache::SaveRecipes()
	{
		if (m_builtAtFirstUse)
			Msg("* [DX12] Pipelines built at first use since the last save: %u", m_builtAtFirstUse);
		m_builtAtFirstUse = 0;

		if (!m_recipesDirty || m_cachePath.empty())
			return;
		CreateDirectoryA(m_cachePath.substr(0, m_cachePath.find_last_of("\\/")).c_str(), nullptr);
		FILE* f = nullptr;
		if (fopen_s(&f, (m_cachePath + ".recipes").c_str(), "wb") != 0 || !f)
			return;
		const uint32_t head[3] = { kRecipeVersion, sizeof(SGraphicsRecipe), uint32_t(m_graphicsRecipes.size()) };
		fwrite(head, sizeof(head), 1, f);
		for (const auto& kv : m_graphicsRecipes)
			fwrite(&kv.second, sizeof(kv.second), 1, f);
		fclose(f);
		m_recipesDirty = false;
	}

	bool CDx12PsoCache::FillRecipe(SGraphicsRecipe& r, const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc)
	{
		if (key.rootSigKind != 0 || desc.InputLayout.NumElements > 16)
			return false;
		r.key = key;
		r.desc = desc;
		r.desc.pRootSignature = nullptr;
		r.desc.VS = r.desc.PS = r.desc.GS = r.desc.HS = r.desc.DS = {};
		r.desc.InputLayout.pInputElementDescs = nullptr;
		for (UINT i = 0; i < desc.InputLayout.NumElements; ++i)
		{
			r.elems[i] = desc.InputLayout.pInputElementDescs[i];
			strncpy_s(r.semantics[i], r.elems[i].SemanticName, _TRUNCATE);
			r.elems[i].SemanticName = nullptr;
		}
		return true;
	}

	void CDx12PsoCache::BuildRecipe(SGraphicsRecipe& r, const D3D12_SHADER_BYTECODE (&code)[5])
	{
		r.desc.pRootSignature = m_modCompatRootSig.Get();
		r.desc.VS = code[0];
		r.desc.PS = code[1];
		r.desc.GS = code[2];
		r.desc.HS = code[3];
		r.desc.DS = code[4];
		for (UINT e = 0; e < r.desc.InputLayout.NumElements; ++e)
			r.elems[e].SemanticName = r.semantics[e];
		r.desc.InputLayout.pInputElementDescs = r.desc.InputLayout.NumElements ? r.elems : nullptr;
		GetOrCreateGraphicsPso(r.key, r.desc);
	}

	void CDx12PsoCache::RecordRecipe(const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc)
	{
		SGraphicsRecipe r;
		if (!m_graphicsRecipes.count(key) && FillRecipe(r, key, desc))
		{
			m_graphicsRecipes.emplace(key, r);
			m_recipesDirty = true;
		}
	}

	// Program type from the version token of a DXBC shader (5 = compute)
	static bool IsComputeDxbc(const std::vector<uint8_t>& s)
	{
		const auto u32At = [&](size_t o) { uint32_t v = 0; if (o + 4 <= s.size()) memcpy(&v, s.data() + o, 4); return v; };
		for (uint32_t i = 0, n = u32At(28); i < n && 32 + i * 4 < s.size(); ++i)
		{
			const uint32_t chunk = u32At(32 + size_t(i) * 4), tag = u32At(chunk);
			if (tag == 0x58454853u || tag == 0x52444853u) // SHEX, SHDR
				return (u32At(size_t(chunk) + 8) >> 16) == 5;
		}
		return false;
	}

	void CDx12PsoCache::Prewarm(const std::vector<std::vector<uint8_t>>& shaders)
	{
		const auto t0 = std::chrono::steady_clock::now();
		std::unordered_map<uint64_t, D3D12_SHADER_BYTECODE> byHash;
		std::vector<uint64_t> compute; // these need nothing but the shader, so all of them can be built
		for (const auto& s : shaders)
		{
			const uint64_t hash = HashBytes(s.data(), s.size());
			if (byHash.emplace(hash, D3D12_SHADER_BYTECODE{ s.data(), s.size() }).second && IsComputeDxbc(s))
				compute.push_back(hash);
		}

		std::vector<SGraphicsRecipe> graphics;
		uint32_t builtBefore = 0;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			builtBefore = m_builtAtFirstUse;
			// Recipes of shaders that are gone (changed mods or settings) are dropped
			for (auto it = m_graphicsRecipes.begin(); it != m_graphicsRecipes.end();)
			{
				const SGraphicsPsoKey& k = it->first;
				bool known = true;
				for (const uint64_t h : { k.vsHash, k.psHash, k.gsHash, k.hsHash, k.dsHash })
					known = known && (h == 0 || byHash.count(h));
				if (known && !m_graphicsPsos.count(k))
					graphics.push_back(it->second);
				if (known || m_graphicsPsos.count(k))
					++it;
				else
				{
					it = m_graphicsRecipes.erase(it);
					m_recipesDirty = true;
				}
			}
		}

		tbb::parallel_for(size_t(0), graphics.size() + compute.size(), [&](size_t i)
		{
			if (i >= graphics.size())
			{
				const uint64_t cs = compute[i - graphics.size()];
				D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
				desc.pRootSignature = m_modCompatComputeRootSig.Get();
				desc.CS = byHash.at(cs);
				GetOrCreateComputePso({ cs, false }, desc);
				return;
			}
			SGraphicsRecipe& r = graphics[i];
			const auto code = [&](uint64_t h) { return h ? byHash.at(h) : D3D12_SHADER_BYTECODE{}; };
			BuildRecipe(r, { code(r.key.vsHash), code(r.key.psHash), code(r.key.gsHash), code(r.key.hsHash), code(r.key.dsHash) });
		});

		std::lock_guard<std::mutex> lock(m_mutex);
		m_builtAtFirstUse = builtBefore;
		Msg("* [DX12] Pipelines built behind the loading screen: %u draw, %u compute in %.0f ms",
			uint32_t(graphics.size()), uint32_t(compute.size()),
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateGraphicsPso(const SGraphicsPsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
		bool* building)
	{
		if (!m_device || CDx12Device::Instance().IsDeviceRemoved())
			return nullptr;

		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_graphicsPsos.find(key);
			if (it != m_graphicsPsos.end())
				return it->second.Get();
		}
		if (building)
		{
			struct SJob
			{
				SGraphicsRecipe      recipe;
				std::vector<uint8_t> code[5];
			};
			auto job = std::make_shared<SJob>();
			if (FillRecipe(job->recipe, key, desc))
			{
				*building = true;
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					if (!m_building.insert(key).second)
						return nullptr;
				}
				const D3D12_SHADER_BYTECODE* stages[5] = { &desc.VS, &desc.PS, &desc.GS, &desc.HS, &desc.DS };
				for (int i = 0; i < 5; ++i)
				{
					const uint8_t* p = static_cast<const uint8_t*>(stages[i]->pShaderBytecode);
					job->code[i].assign(p, p + stages[i]->BytecodeLength); // the shader may be freed meanwhile
				}
				++m_backgroundBuilds;
				static tbb::task_arena s_arena(4, 0); // own arena, so the game's threads never pick these up while they wait
				s_arena.enqueue([this, job]
				{
					const auto code = [&](int i) { return D3D12_SHADER_BYTECODE{ job->code[i].data(), job->code[i].size() }; };
					BuildRecipe(job->recipe, { code(0), code(1), code(2), code(3), code(4) });
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						m_building.erase(job->recipe.key);
					}
					--m_backgroundBuilds;
				});
				return nullptr;
			}
		}
		// Built without the lock, so many can be built at once

		ComPtr<ID3D12PipelineState> pso;
		wchar_t libName[64];
		swprintf_s(libName, L"G_%016llX", static_cast<unsigned long long>(SGraphicsKeyHash{}(key)));

		if (m_pipelineLib)
		{
			std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
			if (m_pipelineLib)
				m_pipelineLib->LoadGraphicsPipeline(libName, &desc, IID_PPV_ARGS(&pso));
		}

		if (!pso)
		{
			// DX12 strict InputLayout validation: ensure every non-system VS input semantic is present
			// in desc.InputLayout (e.g. legacy packed SHORT4 TEXCOORD0 carrying lightmap UV in .zw
			// while the shader declares separate TEXCOORD0 + TEXCOORD1).
			D3D12_GRAPHICS_PIPELINE_STATE_DESC effectiveDesc = desc;
			std::vector<D3D12_INPUT_ELEMENT_DESC> paddedElems;
			std::vector<std::string> ownedSemanticNames;
			if (desc.VS.pShaderBytecode && desc.VS.BytecodeLength > 0 && desc.InputLayout.NumElements > 0)
			{
				ComPtr<ID3D12ShaderReflection> vsRefl;
				if (SUCCEEDED(D3DReflect(desc.VS.pShaderBytecode, desc.VS.BytecodeLength, IID_PPV_ARGS(&vsRefl))) && vsRefl)
				{
					D3D12_SHADER_DESC sd{};
					if (SUCCEEDED(vsRefl->GetDesc(&sd)) && sd.InputParameters > 0)
					{
						for (UINT p = 0; p < sd.InputParameters; ++p)
						{
							D3D12_SIGNATURE_PARAMETER_DESC param{};
							if (FAILED(vsRefl->GetInputParameterDesc(p, &param)) || !param.SemanticName)
								continue;
							if (_strnicmp(param.SemanticName, "SV_", 3) == 0)
								continue;
							bool found = false;
							for (UINT e = 0; e < desc.InputLayout.NumElements; ++e)
							{
								const auto& ie = desc.InputLayout.pInputElementDescs[e];
								if (ie.SemanticName && _stricmp(ie.SemanticName, param.SemanticName) == 0 &&
									ie.SemanticIndex == param.SemanticIndex)
								{
									found = true;
									break;
								}
							}
							if (!found)
							{
								if (paddedElems.empty())
								{
									paddedElems.assign(desc.InputLayout.pInputElementDescs,
										desc.InputLayout.pInputElementDescs + desc.InputLayout.NumElements);
									ownedSemanticNames.reserve(8);
								}
								ownedSemanticNames.emplace_back(param.SemanticName);
								D3D12_INPUT_ELEMENT_DESC synth{};
								synth.SemanticName = ownedSemanticNames.back().c_str();
								synth.SemanticIndex = param.SemanticIndex;
								synth.InputSlot = 0;
								synth.AlignedByteOffset = 0;
								synth.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
								synth.InstanceDataStepRate = 0;

								// Packed SHORT4 TEXCOORD0 (.xy = base UV, .zw = lightmap UV) -> alias TEXCOORD1 to +4 bytes
								bool aliasedPackedTc = false;
								if (_stricmp(param.SemanticName, "TEXCOORD") == 0 && param.SemanticIndex == 1)
								{
									for (UINT e = 0; e < desc.InputLayout.NumElements; ++e)
									{
										const auto& ie = desc.InputLayout.pInputElementDescs[e];
										if (ie.SemanticName && _stricmp(ie.SemanticName, "TEXCOORD") == 0 &&
											ie.SemanticIndex == 0 &&
											(ie.Format == DXGI_FORMAT_R16G16B16A16_SINT || ie.Format == DXGI_FORMAT_R16G16B16A16_SNORM))
										{
											synth.InputSlot = ie.InputSlot;
											synth.AlignedByteOffset = ie.AlignedByteOffset + 4;
											synth.Format = (ie.Format == DXGI_FORMAT_R16G16B16A16_SINT)
												? DXGI_FORMAT_R16G16_SINT : DXGI_FORMAT_R16G16_SNORM;
											aliasedPackedTc = true;
											break;
										}
									}
								}
								if (!aliasedPackedTc)
								{
									if (param.ComponentType == D3D_REGISTER_COMPONENT_SINT32)
										synth.Format = DXGI_FORMAT_R16G16_SINT;
									else if (param.ComponentType == D3D_REGISTER_COMPONENT_UINT32)
										synth.Format = DXGI_FORMAT_R8G8B8A8_UINT;
									else
										synth.Format = DXGI_FORMAT_R32G32B32_FLOAT;
								}
								paddedElems.push_back(synth);
							}
						}
						if (!paddedElems.empty())
						{
							// Re-anchor semantic pointers in case vector reallocated
							const size_t baseCount = desc.InputLayout.NumElements;
							for (size_t i = 0; i < ownedSemanticNames.size(); ++i)
								paddedElems[baseCount + i].SemanticName = ownedSemanticNames[i].c_str();
							effectiveDesc.InputLayout.pInputElementDescs = paddedElems.data();
							effectiveDesc.InputLayout.NumElements = static_cast<UINT>(paddedElems.size());
						}
					}
				}
			}

			// DX12 strict VS/GS/DS -> PS signature linkage: remap legacy DX11 PS input registers
			// (e.g. models_scope_zwrite declaring only SV_Position at v0 while deffer_model_flat outputs it at o3).
			std::vector<uint8_t> patchedPsBytecode;
			if (effectiveDesc.PS.pShaderBytecode && effectiveDesc.PS.BytecodeLength >= 32)
			{
				const D3D12_SHADER_BYTECODE& upstreamBc =
					effectiveDesc.DS.BytecodeLength ? effectiveDesc.DS :
					(effectiveDesc.GS.BytecodeLength ? effectiveDesc.GS : effectiveDesc.VS);
				if (RemapDxbcPsInputRegisters(upstreamBc, effectiveDesc.PS, patchedPsBytecode) && !patchedPsBytecode.empty())
				{
					effectiveDesc.PS.pShaderBytecode = patchedPsBytecode.data();
					effectiveDesc.PS.BytecodeLength = patchedPsBytecode.size();
				}
			}

			HRESULT hr = m_device->CreateGraphicsPipelineState(&effectiveDesc, IID_PPV_ARGS(&pso));
			if (FAILED(hr) || !pso)
			{
				std::string layoutStr;
				for (UINT i = 0; i < desc.InputLayout.NumElements; ++i)
				{
					const auto& e = desc.InputLayout.pInputElementDescs[i];
					char buf[64];
					snprintf(buf, sizeof(buf), "%s%s%u(fmt=%u,off=%u)",
						i ? "," : "", e.SemanticName ? e.SemanticName : "?", e.SemanticIndex,
						unsigned(e.Format), unsigned(e.AlignedByteOffset));
					layoutStr += buf;
				}
				const auto& b0 = desc.BlendState.RenderTarget[0];
				const bool devRemoved = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET);
				if (devRemoved && m_device)
				{
					const HRESULT reason = m_device->GetDeviceRemovedReason();
					Msg("! [DX12] CreateGraphicsPipelineState DEVICE REMOVED: hr=0x%08X reason=0x%08X", hr, reason);
					CDx12Device::Instance().MarkDeviceRemoved(reason);
				}
				Msg("! [DX12] CreateGraphicsPipelineState failed: hr=0x%08X vs=%016llX ps=%016llX gs=%d hs=%d ds=%d topo=%u rtvs=%u rtv0=%u dsv=%u blend=(en=%d,s=%u,d=%u,sA=%u,dA=%u,ind=%d) ds=(z=%d,zw=%d,zf=%u,st=%d) layout=[%s]",
					hr,
					static_cast<unsigned long long>(key.vsHash),
					static_cast<unsigned long long>(key.psHash),
					desc.GS.BytecodeLength ? 1 : 0,
					desc.HS.BytecodeLength ? 1 : 0,
					desc.DS.BytecodeLength ? 1 : 0,
					unsigned(desc.PrimitiveTopologyType),
					desc.NumRenderTargets,
					unsigned(desc.RTVFormats[0]),
					unsigned(desc.DSVFormat),
					int(b0.BlendEnable), unsigned(b0.SrcBlend), unsigned(b0.DestBlend),
					unsigned(b0.SrcBlendAlpha), unsigned(b0.DestBlendAlpha),
					int(desc.BlendState.IndependentBlendEnable),
					int(desc.DepthStencilState.DepthEnable), int(desc.DepthStencilState.DepthWriteMask),
					unsigned(desc.DepthStencilState.DepthFunc), int(desc.DepthStencilState.StencilEnable),
					layoutStr.c_str());
				// Cache nullptr so we don't re-attempt a failing PSO every draw (unless device was removed)
				if (!devRemoved)
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					m_graphicsPsos.emplace(key, nullptr);
				}
				return nullptr;
			}
			if (m_pipelineLib)
			{
				std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
				if (m_pipelineLib && SUCCEEDED(m_pipelineLib->StorePipeline(libName, pso.Get())))
					m_libDirty = true;
			}
		}

		std::lock_guard<std::mutex> lock(m_mutex);
		RecordRecipe(key, desc);
		++m_builtAtFirstUse;
		++m_graphicsPsoCount;
		return m_graphicsPsos.emplace(key, std::move(pso)).first->second.Get();
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateComputePso(const SComputePsoKey& key, const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc)
	{
		if (!m_device || CDx12Device::Instance().IsDeviceRemoved())
			return nullptr;

		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_computePsos.find(key);
			if (it != m_computePsos.end())
				return it->second.Get();
		}

		ComPtr<ID3D12PipelineState> pso;
		wchar_t libName[64];
		swprintf_s(libName, L"C_%016llX", static_cast<unsigned long long>(SComputeKeyHash{}(key)));

		if (m_pipelineLib)
		{
			std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
			if (m_pipelineLib)
				m_pipelineLib->LoadComputePipeline(libName, &desc, IID_PPV_ARGS(&pso));
		}

		if (!pso)
		{
			HRESULT hr = m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
			if (FAILED(hr) || !pso)
			{
				if ((hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) && m_device)
					CDx12Device::Instance().MarkDeviceRemoved(m_device->GetDeviceRemovedReason());
				Msg("! [DX12] CreateComputePipelineState failed: hr=0x%08X", hr);
				return nullptr;
			}
			if (m_pipelineLib)
			{
				std::lock_guard<std::mutex> libLock(m_pipelineLibMutex);
				if (m_pipelineLib && SUCCEEDED(m_pipelineLib->StorePipeline(libName, pso.Get())))
					m_libDirty = true;
			}
		}

		std::lock_guard<std::mutex> lock(m_mutex);
		++m_builtAtFirstUse;
		++m_computePsoCount;
		return m_computePsos.emplace(key, std::move(pso)).first->second.Get();
	}

	ID3D12PipelineState* CDx12PsoCache::GetOrCreateMeshShaderPso(const SMeshShaderPsoKey& key, const SMeshShaderPsoDesc& desc)
	{
		if (!m_device || !desc.pRootSignature || !desc.MS.pShaderBytecode || desc.MS.BytecodeLength == 0)
			return nullptr;

		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_meshPsos.find(key);
		if (it != m_meshPsos.end())
			return it->second.Get();

		ComPtr<ID3D12Device2> dev2;
		if (FAILED(m_device->QueryInterface(IID_PPV_ARGS(&dev2))) || !dev2)
		{
			m_meshPsos.emplace(key, nullptr);
			return nullptr;
		}

		// Build standard 8-byte-aligned D3D12_PIPELINE_STATE_STREAM_DESC for AS + MS + PS
		struct alignas(void*) SSubRootSig     { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE; ID3D12RootSignature* v = nullptr; };
		struct alignas(void*) SSubAS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubMS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubPS          { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS; D3D12_SHADER_BYTECODE v{}; };
		struct alignas(void*) SSubBlend       { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND; D3D12_BLEND_DESC v{}; };
		struct alignas(void*) SSubSampleMask  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK; UINT v = UINT_MAX; };
		struct alignas(void*) SSubRaster      { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER; D3D12_RASTERIZER_DESC v{}; };
		struct alignas(void*) SSubDepthSt     { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL; D3D12_DEPTH_STENCIL_DESC v{}; };
		struct alignas(void*) SSubRtvFormats  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS; D3D12_RT_FORMAT_ARRAY v{}; };
		struct alignas(void*) SSubDsvFormat   { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT; DXGI_FORMAT v = DXGI_FORMAT_UNKNOWN; };
		struct alignas(void*) SSubSampleDesc  { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE t = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC; DXGI_SAMPLE_DESC v{ 1, 0 }; };

		struct SMeshStream
		{
			SSubRootSig    rs;
			SSubAS         as;
			SSubMS         ms;
			SSubPS         ps;
			SSubBlend      blend;
			SSubSampleMask sampleMask;
			SSubRaster     raster;
			SSubDepthSt    depthStencil;
			SSubRtvFormats rtvFormats;
			SSubDsvFormat  dsvFormat;
			SSubSampleDesc sampleDesc;
		} stream{};

		stream.rs.v = desc.pRootSignature;
		stream.as.v = desc.AS;
		stream.ms.v = desc.MS;
		stream.ps.v = desc.PS;
		stream.blend.v = desc.BlendState;
		stream.sampleMask.v = desc.SampleMask;
		stream.raster.v = desc.RasterizerState;
		stream.depthStencil.v = desc.DepthStencilState;
		stream.rtvFormats.v = desc.RTVFormats;
		stream.dsvFormat.v = desc.DSVFormat;
		stream.sampleDesc.v = desc.SampleDesc;

		D3D12_PIPELINE_STATE_STREAM_DESC streamDesc{};
		streamDesc.SizeInBytes = sizeof(stream);
		streamDesc.pPipelineStateSubobjectStream = &stream;

		ComPtr<ID3D12PipelineState> pso;
		const HRESULT hr = dev2->CreatePipelineState(&streamDesc, IID_PPV_ARGS(&pso));
		if (FAILED(hr) || !pso)
		{
			Msg("! [DX12] CreatePipelineState(MeshShader AS/MS) failed: hr=0x%08X", hr);
			m_meshPsos.emplace(key, nullptr);
			return nullptr;
		}

		ID3D12PipelineState* raw = pso.Get();
		m_meshPsos.emplace(key, std::move(pso));
		++m_meshPsoCount;
		return raw;
	}
}
