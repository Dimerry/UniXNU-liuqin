// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "read_ahead.h"

#include <algorithm>
#include <map>
#include <optional>
#include <vector>

#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_deref.h"

namespace compiler {
namespace {

// Whether it is read from the argument record.
bool isRead(nir_scalar scalar) {
    return nir_scalar_is_intrinsic(scalar) && nir_scalar_intrinsic_op(scalar) == nir_intrinsic_load_deref &&
           (nir_intrinsic_access(nir_instr_as_intrinsic(nir_def_instr(scalar.def))) & ACCESS_CAN_SPECULATE);
}

}  // namespace

bool fromRecord(nir_def *slot) {
    auto scalar = nir_scalar_resolved(slot, 0);
    while (nir_scalar_is_alu(scalar) && (nir_scalar_alu_op(scalar) == nir_op_u2u32 || nir_scalar_alu_op(scalar) == nir_op_u2u64 || nir_scalar_alu_op(scalar) == nir_op_iadd))
        scalar = nir_scalar_chase_alu_src(scalar, 0);
    return isRead(scalar);
}

namespace {

// A load of a constant buffer that only some fibers do may be done for all of them ahead of the draw only if the memory is there. It is
// where every way through the function reads as far into the same buffer: Core Animation's colour curves are a line below a value and a
// power above it, each with parameters of its own, and read them for each pixel otherwise. It also is on the last page that is read so.
class BufferReach {
public:
    static bool use(nir_shader *shader) {
        nir_function_impl *impl = nir_shader_get_entrypoint(shader);
        bool progress = false;
        const Reach always = through(&impl->body).reach;
        std::vector<Read> beyond;
        nir_foreach_block(block, impl) nir_foreach_instr(instruction, block) {
            auto read = readOf(instruction);
            const unsigned access = read ? nir_intrinsic_access(read->load) : 0;
            if (!(access & ACCESS_NON_WRITEABLE) || !(access & ACCESS_CAN_REORDER) || access & ACCESS_CAN_SPECULATE) continue;
            auto it = always.find(read->buffer);
            if (it == always.end()) continue;
            if (read->end <= it->second) {
                nir_intrinsic_set_access(read->load, gl_access_qualifier(access | ACCESS_CAN_SPECULATE));
                progress = true;
            }
            else if (read->end - it->second < pageBytes && beyond.size() < 32) beyond.push_back(*read);
        }
        for (auto &read : beyond) loadIfOnPage(impl, read, always.at(read.buffer));
        return nir_progress(progress || !beyond.empty(), impl, nir_metadata_none);
    }

private:
    static constexpr unsigned pageBytes = 4096;        // the least that the GPU maps
    using Reach = std::map<const nir_def *, uint64_t>;             // from a buffer's address, the bytes that are read or lie before what is
    struct Read {
        nir_intrinsic_instr *load;
        nir_def *buffer;
        uint64_t start, end;
    };
    struct Way {
        Reach reach;
        bool ends;                                     // what comes after may not run
    };

    // The address of a buffer in the argument record, whole or put together from its halves.
    static bool isBinding(nir_def *address) {
        auto *pack = nir_def_as_alu_or_null(address);
        const bool split = pack && pack->op == nir_op_pack_64_2x32_split;
        if (!split && !(pack && pack->op == nir_op_pack_64_2x32)) return isRead(nir_scalar_resolved(address, 0));
        const auto half = [&](unsigned n) { return split ? nir_scalar_resolved(pack->src[n].src.ssa, pack->src[n].swizzle[0]) : nir_scalar_resolved(pack->src[0].src.ssa, pack->src[0].swizzle[n]); };
        const auto low = half(0), high = half(1);
        return low.def == high.def && high.comp == low.comp + 1 && isRead(low);
    }

    // A load at a known place of a buffer that is bound: its start is in the buffer too, even if nothing reads there.
    static std::optional<Read> readOf(nir_instr *instruction) {
        if (instruction->type != nir_instr_type_intrinsic) return {};
        auto *load = nir_instr_as_intrinsic(instruction);
        if (load->intrinsic != nir_intrinsic_load_deref) return {};
        auto *place = nir_src_as_deref(load->src[0]);
        if (!nir_deref_mode_is(place, nir_var_mem_global)) return {};
        int64_t offset = 0;
        for (;;) {
            if (place->deref_type == nir_deref_type_cast) {
                auto *from = nir_src_as_deref(place->parent);
                if (!from) break;
                place = from;
                continue;
            }
            auto *parent = nir_deref_instr_parent(place);
            if (!parent) return {};
            if (place->deref_type == nir_deref_type_struct) offset += glsl_get_struct_field_offset(parent->type, place->strct.index);
            else if ((place->deref_type == nir_deref_type_array || place->deref_type == nir_deref_type_ptr_as_array) && nir_src_is_const(place->arr.index))
                offset += nir_src_as_int(place->arr.index) * int64_t(nir_deref_instr_array_stride(place));
            else return {};
            place = parent;
        }
        if (offset < 0 || !isBinding(place->parent.ssa)) return {};
        return Read{load, place->parent.ssa, uint64_t(offset), uint64_t(offset) + load->def.num_components * load->def.bit_size / 8};
    }

    // What is read whichever way LIST is gone through. Nothing is counted in loops, or after one that may not end.
    static Way through(exec_list *list) {
        Way way{};
        foreach_list_typed(nir_cf_node, node, node, list) {
            if (node->type == nir_cf_node_block) {
                nir_foreach_instr(instruction, nir_cf_node_as_block(node)) {
                    if (instruction->type == nir_instr_type_jump) return way.ends = true, way;
                    if (auto read = readOf(instruction)) extend(way.reach, read->buffer, read->end);
                }
            } else if (node->type == nir_cf_node_if) {
                auto *choice = nir_cf_node_as_if(node);
                const Way a = through(&choice->then_list), b = through(&choice->else_list);
                for (auto &[buffer, end] : a.reach)
                    if (auto it = b.reach.find(buffer); it != b.reach.end()) extend(way.reach, buffer, std::min(end, it->second));
                if (a.ends || b.ends) return way.ends = true, way;
            } else return way.ends = true, way;
        }
        return way;
    }
    static void extend(Reach &reach, const nir_def *buffer, uint64_t end) {
        auto &known = reach[buffer];
        known = std::max(known, end);
    }

    // Reads the start of the buffer ahead of the draw instead, and what is asked for where it is, should a page begin before its end.
    static void loadIfOnPage(nir_function_impl *impl, const Read &read, uint64_t known) {
        nir_builder builder = nir_builder_at(nir_before_instr(&read.load->instr)), *b = &builder;
        auto *place = nir_src_as_deref(read.load->src[0]);
        uint32_t alignment, past;
        if (!nir_get_explicit_deref_align(place, true, &alignment, &past)) alignment = read.load->def.bit_size / 8, past = 0;
        nir_def *lastKnown = nir_iadd_imm(b, nir_iand_imm(b, nir_unpack_64_2x32_split_x(b, read.buffer), pageBytes - 1), known - 1);
        nir_def *onPage = nir_ult_imm(b, nir_iadd_imm(b, nir_iand_imm(b, lastKnown, pageBytes - 1), read.end - known), pageBytes);
        nir_if *choice = nir_push_if(b, onPage);
        nir_def *address = nir_iadd(b, read.buffer, nir_u2u64(b, nir_bcsel(b, onPage, nir_imm_int(b, read.start), nir_imm_int(b, 0))));
        auto *there = nir_build_deref_cast_with_alignment(b, address, nir_var_mem_global, place->type, 0, alignment, past);
        nir_def *ahead = nir_load_deref_with_access(b, there, gl_access_qualifier(nir_intrinsic_access(read.load) | ACCESS_CAN_SPECULATE));
        nir_push_else(b, choice);
        nir_def *inPlace = nir_load_deref_with_access(b, place, nir_intrinsic_access(read.load));
        nir_pop_if(b, choice);
        nir_def_replace(&read.load->def, nir_if_phi(b, ahead, inPlace));
    }
};

}  // namespace

void readAhead(nir_shader *shader) { NIR_PASS(_, shader, BufferReach::use); }

}  // namespace compiler
