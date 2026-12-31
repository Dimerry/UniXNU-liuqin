// SPDX-License-Identifier: BSD-2-Clause-Patent
// The compiler for the tests: bitcode and key to the header of a compiled stage and the NIR of its hardware stages, each serialized
// behind its size. The GPU's own code, which nothing here can run, has to come out as well.
#include "../../compiler/compiler.h"
#include "../../compiler/machine_code.h"
#include "../../compiler/read_ahead.h"

#include <cstring>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/Support/MemoryBuffer.h>

#include "compiler/nir/nir_serialize.h"
#include "util/blob.h"

static void optimize(nir_shader *shader) {
    bool progress;
    do {
        progress = false;
        NIR_PASS(progress, shader, nir_lower_vars_to_ssa);
        NIR_PASS(progress, shader, nir_opt_copy_prop);
        NIR_PASS(progress, shader, nir_opt_dce);
        NIR_PASS(progress, shader, nir_opt_cse);
        NIR_PASS(progress, shader, nir_opt_constant_folding);
        NIR_PASS(progress, shader, nir_opt_loop_unroll);
    } while (progress);
}

// Does ahead of every branch what may be done there: a load that was wrongly said to be safe is then done, and ends the test.
static bool speculate(nir_shader *shader) {
    nir_function_impl *impl = nir_shader_get_entrypoint(shader);
    nir_metadata_require(impl, nir_metadata_block_index);
    bool progress = false;
    nir_foreach_block_safe(block, impl) {
        if (block->cf_node.parent->type != nir_cf_node_if) continue;
        nir_cf_node *choice = block->cf_node.parent;
        nir_block *before = nir_cf_node_as_block(nir_cf_node_prev(choice));
        nir_foreach_instr_safe(instruction, block) {
            if (instruction->type == nir_instr_type_phi || !nir_instr_can_speculate(instruction)) continue;
            if (!nir_foreach_src(instruction, [](nir_src *src, void *last) { return nir_def_block(src->ssa)->index <= static_cast<nir_block *>(last)->index; }, before)) continue;
            nir_instr_move(nir_before_cf_node(choice), instruction);
            progress = true;
        }
    }
    return nir_progress(progress, impl, nir_metadata_control_flow);
}

// Returns the NIR's size, or -1 with a sentence in error.
extern "C" __attribute__((visibility("default"))) int64_t translate(const void *bitcode, size_t size, const shader::CompileKey *key, shader::CompiledStage *stage, void *nir, size_t capacity, char error[512]) try {
    static compiler::CodeGenerator generator;
    static std::string problem;
    static auto whole = compiler::Compiler::create(problem);
    auto code = whole->compile({static_cast<const uint8_t *>(bitcode), size}, *key);
    if (auto *why = std::get_if<std::string>(&code)) throw compiler::Refusal(*why);
    llvm::LLVMContext context;
    auto module = llvm::parseBitcodeFile(llvm::MemoryBufferRef(llvm::StringRef(static_cast<const char *>(bitcode), size), "function"), context);
    if (!module) throw compiler::Refusal(llvm::toString(module.takeError()));
    const auto entry = compiler::readEntryPoint(**module);
    auto result = compiler::Translator(entry, **module, *key, generator.options()).run();
    memcpy(stage, std::get<0>(code).data(), sizeof *stage);
    auto *to = static_cast<uint8_t *>(nir);
    size_t written = 0;
    for (auto *s : result.stages) {
        optimize(s);                                   // as the back end does before
        compiler::readAhead(s);
        while (speculate(s));
        blob bytes;
        blob_init(&bytes);
        nir_serialize(&bytes, s, false);
        ralloc_free(s);
        const uint64_t length = bytes.size;
        if (written + sizeof length + length > capacity) throw compiler::Refusal("The NIR does not fit");
        memcpy(to + written, &length, sizeof length);
        memcpy(to + written + sizeof length, bytes.data, length);
        written += sizeof length + length;
        blob_finish(&bytes);
    }
    return written;
} catch (const std::exception &e) {
    snprintf(error, 512, "%s", e.what());
    return -1;
}
