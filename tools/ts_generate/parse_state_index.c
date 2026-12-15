#include "parse_state_index.h"

void ts_parse_state_index_init(TsParseStateIndex *index, TsReadParseItemEntry read_entry,
                               TsReadParseStep read_step, TsParseItemStringHash hash_text) {
    *index = (TsParseStateIndex){.read_entry = read_entry, .read_step = read_step, .hash_text = hash_text};
    intmap_init(&index->states_by_hash, sizeof(size_t));
    intmap_init(&index->cores_by_hash, sizeof(size_t));
}

void ts_parse_state_index_free(TsParseStateIndex *index) {
    intmap_free(&index->states_by_hash);
    intmap_free(&index->cores_by_hash);
    array_free(&index->states);
}

static size_t mix(size_t h, size_t v) { return h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2)); }

static bool same_set(const TsParseStateIndex *index, TsParseItemSetView left, TsParseItemSetView right, bool core) {
    if (left.count != right.count) return false;
    for (size_t i = 0; i < left.count; ++i) {
        const TsParseItemEntryView a = index->read_entry(left.entries, i), b = index->read_entry(right.entries, i);
        if (!ts_parse_item_equal(a.item, b.item, index->read_step)) return false;
        if (!core && (a.reserved != b.reserved || ts_tokens_compare(a.lookaheads, b.lookaheads) != 0)) return false;
    }
    return true;
}

size_t ts_parse_state_intern(TsParseStateIndex *index, TsParseItemSetView set, size_t *core, bool *added) {
    size_t state_hash = set.count, core_hash = set.count;
    for (size_t i = 0; i < set.count; ++i) {
        const TsParseItemEntryView entry = index->read_entry(set.entries, i);
        const size_t item_hash = ts_parse_item_hash(entry.item, index->read_step, index->hash_text);
        core_hash = mix(core_hash, item_hash);
        state_hash = mix(state_hash, item_hash);
        state_hash = mix(state_hash, ts_tokens_hash(entry.lookaheads));
        state_hash = mix(state_hash, entry.reserved);
    }

    // A zero link ends the chain, and nonzero links are state IDs plus one.
    size_t *state_head = intmap_put(&index->states_by_hash, state_hash, NULL);
    for (size_t i = *state_head; i; i = index->states.items[i - 1].next_state) {
        const TsIndexedParseState *state = &index->states.items[i - 1];
        if (same_set(index, state->set, set, false)) {
            *core = state->core;
            *added = false;
            return i - 1;
        }
    }

    size_t *core_head = intmap_put(&index->cores_by_hash, core_hash, NULL);
    size_t existing_core = 0;
    for (size_t i = *core_head; i; i = index->states.items[i - 1].next_core) {
        if (same_set(index, index->states.items[i - 1].set, set, true)) {
            existing_core = i;
            break;
        }
    }
    const size_t id = index->states.len;
    TsIndexedParseState state = {.set = set, .next_state = *state_head};
    if (existing_core) {
        state.core = index->states.items[existing_core - 1].core;
    } else {
        state.core = index->core_count++;
        state.next_core = *core_head;
        *core_head = id + 1;
    }
    *state_head = id + 1;
    array_push(&index->states, state);
    *core = state.core;
    *added = true;
    return id;
}
