// A sampled read whose handle is a word of one of the game's uniform banks is lowered to the host's texture and sampler pools by
// the IDs the word holds (IGpuAccessor.QueryHostBindlessPoolHandles) instead of a direct binding of that bank's word, which the
// runtime never binds (o2n_shpack.py skips bindless textures with cbuf_slot >= 0). A buffer texture, and a host without the pools,
// keep the direct binding; a bindless size query takes its shape from the GPU state as the direct path does.
// `dotnet o2n_xlate.dll selftest`.

using Ryujinx.Graphics.Shader;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using Ryujinx.Graphics.Shader.Translation.Optimizations;
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;

static class BindlessPoolHandleTest
{
    const int Pool = 4096;

    sealed class Accessor : IGpuAccessor
    {
        readonly bool _pools;
        readonly byte[] _code;
        int _tex;
        public SamplerType HandleType = SamplerType.Texture2D;

        public Accessor(bool pools, byte[] code = null) { _pools = pools; _code = code; }

        public bool QueryHostBindlessPoolHandles() => _pools;
        public SamplerType QuerySamplerType(int handle, int cbufSlot = -1) => HandleType;
        public SetBindingPair CreateConstantBufferBinding(int index) => new(0, index);
        public SetBindingPair CreateStorageBufferBinding(int index) => new(0, index);
        public SetBindingPair CreateImageBinding(int count, bool isBuffer) => new(0, _tex += count);
        public SetBindingPair CreateTextureBinding(int count, bool isBuffer) => new(0, _tex += count);
        public int QuerySamplerArrayLengthFromPool() => Pool;
        public int QueryTextureArrayLengthFromBuffer(int slot) => 32;
        public int QueryTextureArrayLengthFromPool() => Pool;
        public ReadOnlySpan<ulong> GetCode(ulong address, int minimumSize) =>
            address >= (ulong)(_code?.Length ?? 0) ? default
                : MemoryMarshal.Cast<byte, ulong>(new ReadOnlySpan<byte>(_code)[(int)address..]);
        public void Log(string message) { }
    }

    static (BasicBlock Block, TextureOperation Tex) Read(Instruction inst, SamplerType type)
    {
        BasicBlock block = new();
        Operand dest = OperandHelper.Local();
        Operand handle = OperandHelper.Cbuf(6, 8);
        Operand[] sources = inst == Instruction.TextureSample
            ? [handle, OperandHelper.Local(), OperandHelper.Local()]
            : [handle, OperandHelper.Const(0)];
        TextureOperation tex = new(inst, type, TextureFormat.Unknown, TextureFlags.Bindless, 0, 0, 0, [dest], sources);

        block.Operations.AddLast(tex);

        return (block, tex);
    }

    static bool HasClamp(LinkedList<INode> operations)
    {
        foreach (INode node in operations)
        {
            if (node is Operation op &&
                op.Inst == Instruction.MinimumU32 &&
                op.GetSource(1).Type == OperandType.Constant &&
                op.GetSource(1).Value == Pool - 1)
            {
                return true;
            }
        }

        return false;
    }

    static bool HasPoolDescriptor(TextureDescriptor[] textures, SamplerType type)
    {
        return Array.Exists(textures, d => d.ArrayLength == Pool && d.Type == type && d.Separate);
    }

    static int Check(bool condition, string what)
    {
        if (condition)
        {
            return 0;
        }

        Console.Error.WriteLine($"bindless-pool-handle: {what}");

        return 1;
    }

    public static int Run()
    {
        int failed = 0;

        // A 2D sample from a game uniform bank, the host binding the pools: the handle's texture and sampler IDs index them.
        {
            var accessor = new Accessor(pools: true);
            var manager = new ResourceManager(ShaderStage.Fragment, accessor);
            (BasicBlock block, TextureOperation tex) = Read(Instruction.TextureSample, SamplerType.Texture2D);

            BindlessElimination.RunPass(block, manager, accessor);

            failed += Check((tex.Flags & TextureFlags.Bindless) == 0, "the pooled sample still carries TextureFlags.Bindless");
            failed += Check(tex.SourcesCount == 4, $"the pooled sample has {tex.SourcesCount} sources, expected texture index, sampler index, x and y");
            failed += Check(HasClamp(block.Operations), "the pooled sample does not clamp its pool indices");
            failed += Check(HasPoolDescriptor(manager.GetTextureDescriptors(), SamplerType.Texture2D), "no 2D pool array was registered");
            failed += Check(Array.Exists(manager.GetTextureDescriptors(), d => d.Type == SamplerType.None && d.ArrayLength == Pool && d.Binding == tex.SamplerBinding), "no sampler pool array was registered");
        }

        // The same read on a host without the pools keeps the direct binding of the bank word.
        {
            var accessor = new Accessor(pools: false);
            var manager = new ResourceManager(ShaderStage.Fragment, accessor);
            (BasicBlock block, TextureOperation tex) = Read(Instruction.TextureSample, SamplerType.Texture2D);

            BindlessElimination.RunPass(block, manager, accessor);

            failed += Check((tex.Flags & TextureFlags.Bindless) == 0, "the direct sample still carries TextureFlags.Bindless");
            failed += Check(tex.SourcesCount == 2, $"the direct sample has {tex.SourcesCount} sources, expected x and y");
            failed += Check(!HasClamp(block.Operations), "the direct sample was lowered to pool arrays");
            failed += Check(Array.Exists(manager.GetTextureDescriptors(), d => d.ArrayLength == 1 && d.CbufSlot == 6 && d.HandleIndex == 8), "the direct sample did not record its bank word");
        }

        // A buffer texture is not in the pools, even on a host that binds them.
        {
            var accessor = new Accessor(pools: true);
            var manager = new ResourceManager(ShaderStage.Fragment, accessor);
            (BasicBlock block, TextureOperation tex) = Read(Instruction.TextureSample, SamplerType.TextureBuffer);

            BindlessElimination.RunPass(block, manager, accessor);

            failed += Check(!HasClamp(block.Operations), "a buffer texture was lowered to pool arrays");
            failed += Check(Array.Exists(manager.GetTextureDescriptors(), d => d.ArrayLength == 1 && d.CbufSlot == 6 && d.Type == SamplerType.TextureBuffer), "the buffer texture did not keep its direct binding");
        }

        // A size query has no shape of its own: the GPU state's type is taken before the pools are indexed.
        {
            var accessor = new Accessor(pools: true) { HandleType = SamplerType.Texture3D };
            var manager = new ResourceManager(ShaderStage.Fragment, accessor);
            (BasicBlock block, TextureOperation tex) = Read(Instruction.TextureQuerySize, SamplerType.Texture2D);

            BindlessElimination.RunPass(block, manager, accessor);

            failed += Check(tex.Type == SamplerType.Texture3D, $"the pooled size query is {tex.Type}, expected the GPU state's Texture3D");
            failed += Check(tex.SourcesCount == 3, $"the pooled size query has {tex.SourcesCount} sources, expected texture index, sampler index and LOD");
            failed += Check(HasPoolDescriptor(manager.GetTextureDescriptors(), SamplerType.Texture3D), "the pooled size query did not register a 3D pool array");
        }

        // A query the GPU state says is a buffer texture keeps the direct binding too.
        {
            var accessor = new Accessor(pools: true) { HandleType = SamplerType.TextureBuffer };
            var manager = new ResourceManager(ShaderStage.Fragment, accessor);
            (BasicBlock block, TextureOperation tex) = Read(Instruction.TextureQuerySize, SamplerType.Texture2D);

            BindlessElimination.RunPass(block, manager, accessor);

            failed += Check(tex.Type == SamplerType.TextureBuffer, $"the buffer size query is {tex.Type}, expected the GPU state's TextureBuffer");
            failed += Check(!HasClamp(block.Operations), "a buffer size query was lowered to pool arrays");
            failed += Check(Array.Exists(manager.GetTextureDescriptors(), d => d.ArrayLength == 1 && d.CbufSlot == 6 && d.Type == SamplerType.TextureBuffer), "the buffer size query did not keep its direct binding");
        }

        failed += Translate();

        Console.WriteLine($"bindless-pool-handle: {(failed == 0 ? "passed" : $"{failed} failed")}");

        return failed == 0 ? 0 : 1;
    }

    // The whole translator on a non-bindless TXQ and TEX whose handle word is c[6][8]: each emitted read takes the pools by
    // that word's IDs (InstEmitAmpereMem.ATxq/ATex and BindlessElimination).
    static int Translate()
    {
        const int headerSize = 0x80;
        const ulong always = 7UL << 12;
        const ulong noWriteBarrier = 7UL << 46;
        const ulong movControl = noWriteBarrier | (0xfUL << 8);

        ShaderProgram TranslateCode(byte[] code, bool pools = true)
        {
            BinaryPrimitives.WriteInt32LittleEndian(code, (int)ShaderStage.Fragment << 10);
            BinaryPrimitives.WriteInt32LittleEndian(code.AsSpan(0x48), 1);   // Output R0 to color 0, component 0.

            var accessor = new Accessor(pools: pools, code: code);
            var options = new TranslationOptions(TargetLanguage.Glsl, TargetApi.OpenGL, TranslationFlags.Ampere);

            return Translator.CreateContext(0, accessor, options).Translate();
        }

        // TXQ R0, c[6][8], R3 (width): the non-bindless size query.
        byte[] query = new byte[headerSize + 3 * 16];
        Emit(query, 0, always | 0x802 | (3UL << 16) | (3UL << 32), movControl);                        // MOV R3, 3 (mip level)
        Emit(query, 1, always | 0xb6f | (3UL << 24) | (8UL << 40) | (6UL << 54), (1UL << 8) | 0xff);   // TXQ R0, c[6][8], R3 (width)
        Emit(query, 2, always | 0x94d, noWriteBarrier | (7UL << 23) | (1UL << 52));                    // EXIT, wait for barrier 0

        ShaderProgram queryProgram = TranslateCode(query);
        string queryGlsl = queryProgram.Code;

        bool queryPooled = queryGlsl.Contains("floatBitsToInt(fp_c6.data[2].x)", StringComparison.Ordinal) &&
            queryGlsl.Contains("sampler2D(uvec2(", StringComparison.Ordinal) &&
            queryGlsl.Contains(", 3).r", StringComparison.Ordinal);

        if (!queryPooled)
        {
            Console.Error.WriteLine($"bindless-pool-handle: the non-bindless TXQ from c[6][8] was not lowered to the pools:\n{queryGlsl}");
            return 1;
        }

        if (!queryProgram.Info.Textures.Any(d => d.Type == SamplerType.Texture2D && d.ArrayLength == Pool))
        {
            Console.Error.WriteLine("bindless-pool-handle: the non-bindless TXQ registered no 2D pool array");
            return 1;
        }

        // TXQ R0, c[6][8], R3 (sample count): the other query form.
        byte[] samplesQuery = new byte[headerSize + 3 * 16];
        Emit(samplesQuery, 0, always | 0x802 | (3UL << 16) | (3UL << 32), movControl);   // MOV R3, 0
        Emit(samplesQuery, 1,
            always | 0xb6f | (3UL << 24) | (8UL << 40) | (6UL << 54) | (1UL << 62),
            (4UL << 8) | 0xff);                                                          // TXQ R0, c[6][8], R3 (samples)
        Emit(samplesQuery, 2, always | 0x94d, noWriteBarrier | (7UL << 23) | (1UL << 52));

        ShaderProgram samplesProgram = TranslateCode(samplesQuery);
        string samplesGlsl = samplesProgram.Code;

        if (!samplesGlsl.Contains("textureSamples(sampler2D(uvec2(", StringComparison.Ordinal) ||
            !samplesProgram.Info.Textures.Any(d => d.Type == SamplerType.Texture2D && d.ArrayLength == Pool))
        {
            Console.Error.WriteLine($"bindless-pool-handle: the non-bindless TXQ sample count from c[6][8] was not lowered to the pools:\n{samplesGlsl}");
            return 1;
        }

        // TEX R0, R4, c[6][8] (2D): the non-bindless sample, the form most of the sampled reads take.
        byte[] sample = new byte[headerSize + 6 * 16];
        Emit(sample, 0, always | 0x802 | (4UL << 16) | (0x3F000000UL << 32), movControl);   // MOV R4, 0.5
        Emit(sample, 1, always | 0x802 | (5UL << 16) | (0x3F000000UL << 32), movControl);   // MOV R5, 0.5
        Emit(sample, 2,
            always | 0xb60 | (4UL << 24) | (8UL << 40) | (6UL << 54) | (1UL << 61),
            (1UL << 8) | (7UL << 17));                                                       // TEX R0, R4, c[6][8] (2D)
        Emit(sample, 3, always | 0x94d, noWriteBarrier | (7UL << 23) | (1UL << 52));         // EXIT, wait for barrier 0

        ShaderProgram sampleProgram = TranslateCode(sample);
        string sampleGlsl = sampleProgram.Code;

        bool samplePooled = sampleGlsl.Contains("floatBitsToInt(fp_c6.data[2].x)", StringComparison.Ordinal) &&
            sampleGlsl.Contains("texture(sampler2D(uvec2(", StringComparison.Ordinal) &&
            sampleGlsl.Contains("vec2(0.5, 0.5)", StringComparison.Ordinal);

        if (!samplePooled)
        {
            Console.Error.WriteLine($"bindless-pool-handle: the non-bindless TEX from c[6][8] was not lowered to the pools:\n{sampleGlsl}");
            return 1;
        }

        if (!sampleProgram.Info.Textures.Any(d => d.Type == SamplerType.Texture2D && d.ArrayLength == Pool))
        {
            Console.Error.WriteLine("bindless-pool-handle: the non-bindless TEX registered no 2D pool array");
            return 1;
        }

        // A host without the pools keeps the direct binding of the bank word, as before.
        ShaderProgram directProgram = TranslateCode(sample, pools: false);
        string directGlsl = directProgram.Code;

        if (directGlsl.Contains("sampler2D(uvec2(", StringComparison.Ordinal) ||
            !directGlsl.Contains("uniform sampler2D fp_t_cb6_", StringComparison.Ordinal) ||
            !directProgram.Info.Textures.Any(d => d.ArrayLength == 1 && d.CbufSlot == 6))
        {
            Console.Error.WriteLine($"bindless-pool-handle: a host without the pools did not keep the direct TEX binding:\n{directGlsl}");
            return 1;
        }

        return 0;

        static void Emit(byte[] code, int index, ulong low, ulong high)
        {
            int offset = headerSize + index * 16;
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(offset), low);
            BinaryPrimitives.WriteUInt64LittleEndian(code.AsSpan(offset + 8), high);
        }
    }
}
