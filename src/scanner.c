#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "tree_sitter/alloc.h"
#include "tree_sitter/array.h"
#include "tree_sitter/parser.h"

enum TokenType {
    DUMMY,  // also works as an error sentinel
    COMMENT,
    VSEMI,
    VOPEN,
    VCLOSE,
    PRAGMA_OPEN,
    PRAGMA_VCLOSE,
    WITH_BEGIN,
    KEYWORD_IN,
};

typedef enum {
    LEX_STATE_NORMAL,
    LEX_STATE_LAYOUT,
    LEX_STATE_BOL,
    LEX_STATE_EMPTY_LAYOUT,
    LEX_STATE_PRAGMA,
} LexState;

static const char* lex_state_names[] = {
    "NORMAL",
    "LAYOUT",
    "BOL",
    "EMP_LAY",
    "PRAGMA",
};

typedef struct {
    Array(LexState) lex_state;
    Array(uint32_t) open_layout;
    bool cur_layout_confirmed;
} Scanner;

#define LAYOUT_CONFIRMED_FLAG (UINT32_C(1) << 31)

static inline void advance(TSLexer *lexer) { lexer->advance(lexer, false); }

static inline void skip(TSLexer *lexer) { lexer->advance(lexer, true); }

static inline LexState cur_lex_state(Scanner *scanner) {
    assert(scanner->lex_state.size > 0);
    return *array_back(&scanner->lex_state);
}

// we use 1-based column count just like Agda
static inline uint32_t lexer_get_column(TSLexer *lexer) {
    uint32_t n = lexer->get_column(lexer);
    assert(n < INT32_MAX);
    return n + 1;
}

static inline bool can_delimit_agda_id(int32_t c) {
    // want   = all ascii except for (idchar or "_")
    // idchar = digit or alpha or op or "'" or "\"
    // op     = one of: "-!#$%&*+/<=>^|~?`[],:"
    return (c >= 0 && c <= 32) || c == 0x7f ||
        c == '"' || c == '(' || c == ')' || c == '.' ||
        c == ';' || c == '@' || c == '{' || c == '}';
}

// Consume `word` when the input continues with it and the word ends there.
static bool at_keyword(TSLexer *lexer, const char *word) {
    for (; *word; word++) {
        if (lexer->lookahead != *word) return false;
        advance(lexer);
    }
    return lexer->eof(lexer) || can_delimit_agda_id(lexer->lookahead);
}

static void nestedComment(TSLexer *lexer) {
    uint32_t depth = 1;
    while (!lexer->eof(lexer)) {
        int32_t prev = lexer->lookahead;
        advance(lexer);
        if (prev == '{' && lexer->lookahead == '-') {
            advance(lexer);
            depth++;
        } else if (prev == '-' && lexer->lookahead == '}') {
            advance(lexer);
            depth--;
            if (depth == 0) break;
        }
    }
    lexer->mark_end(lexer);
    // might reach EOF before closing a comment
    lexer->result_symbol = depth == 0 ? COMMENT : DUMMY;
}

static void confirmTentativeBlocks(Scanner *scanner, uint32_t mcol) {
    for (uint32_t i = scanner->open_layout.size; i--; ) {
        uint32_t col = scanner->open_layout.contents[i] & INT32_MAX;
        if (col < mcol) {
            scanner->open_layout.contents[i] = scanner->open_layout.contents[i] | LAYOUT_CONFIRMED_FLAG;
            mcol = col;
        } else {
            break;
        }
    }
}

static void confirmLayout(Scanner *scanner) {
    if (scanner->lex_state.size) {
        LexState s = cur_lex_state(scanner);
        if (s == LEX_STATE_LAYOUT) {
            // confirmLayoutComing
            scanner->cur_layout_confirmed = true;
            return;
        }
    }

    // confirmLayoutAtNewLine = confirmTentativeBlocks Nothing
    confirmTentativeBlocks(scanner, UINT32_MAX);
}

bool tree_sitter_agda_external_scanner_scan(void *payload, TSLexer *lexer,
                                            const bool *valid_symbols) {
    Scanner *scanner = (Scanner *)payload;

    if (valid_symbols[DUMMY]) {
        // in error recovery, do nothing
        return false;
    }

    if (valid_symbols[WITH_BEGIN]) {
        lexer->result_symbol = WITH_BEGIN;
        return true;
    }

    if (valid_symbols[PRAGMA_VCLOSE]) {
        (void) array_pop(&scanner->lex_state);
        lexer->result_symbol = PRAGMA_VCLOSE;
        return true;
    }

    // A dedent can close several blocks at the same byte. Each scan must look past the newline to measure indentation
    // without extending the closing block into the next declaration. Comments mark their own end. ~keep
    lexer->mark_end(lexer);
    while (true) {
        assert(scanner->lex_state.size > 0);
        lexer->log(lexer, "!!! Enter loop with lex state len %u, top %-6s, layout can open? %d, can close? %d, lookahead=%d",
            scanner->lex_state.size, lex_state_names[cur_lex_state(scanner)], valid_symbols[VOPEN], valid_symbols[VCLOSE], lexer->lookahead);

        LexState lst = cur_lex_state(scanner);

        // detect layout keyword via an expected extra vopen token before scanning
        // any input, to avoid dealing with lookaheads
        if (lst == LEX_STATE_NORMAL && valid_symbols[VOPEN]) {
            // --- withLayout -> enterLayout
            lexer->log(lexer, "!!! NORMAL & can emit vopen, switch to LAYOUT");
            array_push(&scanner->lex_state, LEX_STATE_LAYOUT);
            continue;
        }

        // A VOPEN follows a layout keyword, so a beginning-of-line state still pending from a block closed just
        // before it (a `;` or `}` after `λ where` clauses) is stale and would hide the new block. ~keep
        if (lst == LEX_STATE_BOL && valid_symbols[VOPEN]) {
            (void) array_pop(&scanner->lex_state);
            array_push(&scanner->lex_state, LEX_STATE_LAYOUT);
            continue;
        }

        // TODO: to avoid the complexity of "#-}" lookahead,
        // hopefully pragma can be approximately parsed entirely by internal scanner
        // note that (f)pragma's whitespace eating behavior is slightly different
        if (lst == LEX_STATE_PRAGMA) {
            return false;
        }

        while (lexer->lookahead == ' ' || lexer->lookahead == '\f' ||
               lexer->lookahead == '\v' || lexer->lookahead == '\r') {
            skip(lexer);
        }
        // A virtual semicolon must consume the newline, so mark it here, before any lookahead for a comment. ~keep
        uint32_t layout_column =
            scanner->open_layout.size == 0 ? 0 : (*array_back(&scanner->open_layout) & INT32_MAX);
        if (lst != LEX_STATE_BOL ||
            (lexer->lookahead != '\n' && !lexer->eof(lexer) && lexer_get_column(lexer) >= layout_column)) {
            lexer->mark_end(lexer);
        }

        // we lookahead at most 2 char
        bool is_eof = lexer->eof(lexer);
        int32_t lookahead0 = lexer->lookahead;
        int32_t lookahead1 = 0;
        uint32_t column_lookahead = 0;

        if (lookahead0 == '\n') {
            if (lst == LEX_STATE_NORMAL) {
                lexer->log(lexer, "!!! NORMAL && peeked '\\n'");
                array_push(&scanner->lex_state, LEX_STATE_BOL);
                // the BOL state will revisit the '\n' char
                continue;
            } else if (lst == LEX_STATE_LAYOUT || lst == LEX_STATE_BOL) {
                lexer->log(lexer, "!!! %s && peeked '\\n'", lex_state_names[lst]);
                confirmLayout(scanner);
                skip(lexer);
                continue;
            }  // else fallthrough
        }

        if (lookahead0 == '-') {
            // comment can be added anywhere in the syntax tree
            advance(lexer);
            lookahead1 = lexer->lookahead;
            column_lookahead = 1;
            if (lookahead1 == '-') {
                // return false;
                advance(lexer);
                lexer->log(lexer, "!!! peeked \"--\", lexing line comment token");
                while (lexer->lookahead && lexer->lookahead != '\n') {
                    advance(lexer);
                }
                confirmLayout(scanner);
                lexer->mark_end(lexer);
                advance(lexer);
                lexer->result_symbol = COMMENT;
                return true;
            } else if (lookahead1 == '}') {
                // TODO: lex "-}" as an error token
                advance(lexer);
                lexer->mark_end(lexer);
                lexer->result_symbol = DUMMY;
                return true;
            }  // else fallthrough
        }

        if (lookahead0 == '{') {
            advance(lexer);
            lookahead1 = lexer->lookahead;
            column_lookahead = 1;
            if (lookahead1 == '-') {
                advance(lexer);
                column_lookahead = 2;

                // not a pragma -> a block comment
                if (lexer->lookahead != '#') {
                    nestedComment(lexer);
                    return true;
                } else if (lst == LEX_STATE_NORMAL) {
                    advance(lexer);
                    lexer->mark_end(lexer);
                    lexer->result_symbol = PRAGMA_OPEN;
                    array_push(&scanner->lex_state, LEX_STATE_PRAGMA);
                    return true;
                }  // else fallthrough
            }
        }

        // NORMAL/BOL/LAYOUT/EMPTY_LAYOUT
        if (lst == LEX_STATE_NORMAL) {
            // special case lexing the token "in" and closing a layout
            if (lookahead0 == 'i') {
                advance(lexer);
                lookahead1 = lexer->lookahead;
                // column_lookahead = 1;  // not used anymore in this branch
                if (lookahead1 != 'n') {
                    return false;
                }
                advance(lexer);
                // column_lookahead = 2;  // not used anymore in this branch
                if (!can_delimit_agda_id(lexer->lookahead)) {
                    return false;
                }

                // with ... in, or let ... in that does not need a layout close
                if (valid_symbols[KEYWORD_IN]) {
                    lexer->log(lexer, "!!! NORMAL & tokenized 'in': a plain keyword");
                    lexer->mark_end(lexer);
                    lexer->result_symbol = KEYWORD_IN;
                    return true;
                }

                // let ... "in" whose "in" should also close a layout
                // FIXME: > 1 because we never wants to pop the outermost layout
                if (valid_symbols[VCLOSE] && scanner->open_layout.size > 1) {
                    // Agda seems to handle this via an error token, but I cannot replicate the exact behavior in tree-sitter
                    lexer->log(lexer, "!!! NORMAL & tokenized 'in': closing a \"let\" block (# open layout=%d)", scanner->open_layout.size);
                    // assert(scanner->open_layout.size > 0);
                    (void) array_pop(&scanner->open_layout);
                    lexer->result_symbol = VCLOSE;
                    return true;
                }

                lexer->log(lexer, "!!! NORMAL & tokenized 'in', but it is not valid here.");
                return false;
            }

            // A block opened inside brackets ends where they close: `(let x = y)`, `(let open M)`. ~keep
            if ((lookahead0 == ')' || lookahead0 == '}') && valid_symbols[VCLOSE] && scanner->open_layout.size > 1) {
                (void) array_pop(&scanner->open_layout);
                lexer->result_symbol = VCLOSE;
                return true;
            }

            // only in normal mode we can fallback to internal lexer
            if (!is_eof) {
                return false;
            }
        }

        // taking epsilon-moves
        if (lst == LEX_STATE_EMPTY_LAYOUT) {
            lexer->log(lexer, "!!! EMPTY_LAYOUT");
            // --- emptyLayout
            (void) array_pop(&scanner->lex_state);
            array_push(&scanner->lex_state, LEX_STATE_BOL);
            lexer->result_symbol = VCLOSE;
            return true;
        }

        if (lst == LEX_STATE_LAYOUT && valid_symbols[VOPEN]) {
            lexer->log(lexer, "!!! LAYOUT, newLayoutBlock: prev layout size %u", scanner->open_layout.size);
            // --- endWith newLayoutBlock
            //   1. popLexState
            (void) array_pop(&scanner->lex_state);

            //   2. newLayoutBlock
            //   2-1. popPendingLayout
            bool pendingIsConfirmed = scanner->cur_layout_confirmed;
            scanner->cur_layout_confirmed = false;

            //   2-2. confirmedLayoutColumn
            int prevOffs = 0;
            for (uint32_t i = scanner->open_layout.size; i--; ) {
                if (scanner->open_layout.contents[i] & LAYOUT_CONFIRMED_FLAG) {
                    prevOffs = scanner->open_layout.contents[i] ^ LAYOUT_CONFIRMED_FLAG;
                    break;
                }
            }
            lexer->log(lexer, "!!! >> pendingConf? %d, prevOffs = %d", pendingIsConfirmed, prevOffs);

            //   2-3. if prevOffs >= offset, then pushLexState, else (confirm top blocks + add layout block)
            uint32_t offs = lexer_get_column(lexer) - column_lookahead;
            lexer->log(lexer, "!!! >> nowOffs = %d", offs);

            if (prevOffs >= offs) {
                array_push(&scanner->lex_state, LEX_STATE_EMPTY_LAYOUT);
            } else {
                if (pendingIsConfirmed) {
                    // confirmTentativeBlocks (Just offs)
                    confirmTentativeBlocks(scanner, offs);
                }

                lexer->log(lexer, "!!! >> push open_layout (%d conf=%d)", offs, pendingIsConfirmed);
                array_push(&scanner->open_layout, offs | (pendingIsConfirmed ? LAYOUT_CONFIRMED_FLAG : 0));
            }

            //   2-4. emit vopen
            lexer->result_symbol = VOPEN;
            return true;
        }

        if (is_eof) {
            // --- popBlock: close all remaining open layouts
            // the original lexer leaves this job to the parser through error recovery
            lexer->log(lexer, "!!! EOF with %d open layout", scanner->open_layout.size);
            if (scanner->open_layout.size > 0) {
                (void) array_pop(&scanner->open_layout);
                lexer->result_symbol = VCLOSE;
                return true;
            } else if (lst == LEX_STATE_NORMAL) {
                // FIXME: emit a dummy token
                return false;
            }
        }

        if (lst == LEX_STATE_BOL) {
            // --- offsideRule: getOffside of the first token on this line
            uint32_t x = lexer_get_column(lexer) - column_lookahead;
            lexer->log(lexer, "!!! BOL scanner->open_layout.size: %d", scanner->open_layout.size);
            uint32_t n = scanner->open_layout.size == 0 ? 0 : (*array_back(&scanner->open_layout) & INT32_MAX);
            lexer->log(lexer, "!!! BOL offsideRule: curr %d vs. prev %d", x, n);

            if (x < n) {
                assert(scanner->open_layout.size > 0);
                // --- popBlock
                (void) array_pop(&scanner->open_layout);
                lexer->result_symbol = VCLOSE;
                return true;
            } else {
                // No declaration or statement starts with `where`, so in the column of a `do` block it ends the
                // block, as in `do` / `a` / `where`. ~keep
                if (x == n && column_lookahead == 0 && valid_symbols[VCLOSE] && scanner->open_layout.size > 1 &&
                    lexer->lookahead == 'w' && at_keyword(lexer, "where")) {
                    (void) array_pop(&scanner->open_layout);
                    lexer->result_symbol = VCLOSE;
                    return true;
                }
                (void) array_pop(&scanner->lex_state);
                if (x == n) {
                    lexer->result_symbol = VSEMI;
                    return true;
                } else {
                    // x > n; this branch may be problematic since it does not emit a token and reenters with an unknown lex state
                    if (column_lookahead != 0) return false;
                    continue;
                }
            }
        }

        // Invalid input can leave a layout pending where the parser accepts no VOPEN. Give up on this position: an assert
        // here aborts the host process, and compiled out it would spin in this loop. ~keep
        return false;
    }

    return false;
}

// The serialized state has a fixed size, so it is packed: one byte per lexer state, and per layout a LEB128 varint of
// its zigzag column difference from the previous one plus the confirmed flag (usually one byte). ~keep
static bool write_varint(char *buffer, uint32_t *at, uint64_t value) {
    do {
        if (*at >= TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
            return false;
        }
        buffer[(*at)++] = (char)((value & 0x7f) | (value > 0x7f ? 0x80 : 0));
        value >>= 7;
    } while (value > 0);
    return true;
}

static bool read_varint(const char *buffer, uint32_t length, uint32_t *at, uint64_t *value) {
    *value = 0;
    for (unsigned shift = 0; shift < 64 && *at < length; shift += 7) {
        uint8_t byte = (uint8_t)buffer[(*at)++];
        *value |= (uint64_t)(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            return true;
        }
    }
    return false;
}

unsigned tree_sitter_agda_external_scanner_serialize(void *payload,
                                                     char *buffer) {
    Scanner *scanner = (Scanner *)payload;
    uint32_t len = 0;

    buffer[len++] = scanner->cur_layout_confirmed;
    if (!write_varint(buffer, &len, scanner->lex_state.size) ||
        scanner->lex_state.size > TREE_SITTER_SERIALIZATION_BUFFER_SIZE - len) {
        return 0;
    }
    for (uint32_t i = 0; i < scanner->lex_state.size; i++) {
        buffer[len++] = (char)scanner->lex_state.contents[i];
    }

    int64_t previous = 0;
    for (uint32_t i = 0; i < scanner->open_layout.size; i++) {
        uint32_t layout = scanner->open_layout.contents[i];
        int64_t column = layout & ~LAYOUT_CONFIRMED_FLAG;
        int64_t delta = column - previous;
        previous = column;
        uint64_t zigzag = delta < 0 ? ((uint64_t)-delta << 1) - 1 : (uint64_t)delta << 1;
        if (!write_varint(buffer, &len, (zigzag << 1) | ((layout & LAYOUT_CONFIRMED_FLAG) != 0))) {
            return 0;
        }
    }

    return len;
}

static void init_state(Scanner *scanner) {
    array_clear(&scanner->lex_state);
    array_push(&scanner->lex_state, LEX_STATE_NORMAL);
    array_push(&scanner->lex_state, LEX_STATE_LAYOUT);
    array_clear(&scanner->open_layout);
    scanner->cur_layout_confirmed = true;
}

void tree_sitter_agda_external_scanner_deserialize(void *payload,
                                                   const char *buffer,
                                                   unsigned length) {
    Scanner *scanner = (Scanner *)payload;
    init_state(scanner);
    if (length == 0) {
        return;
    }

    uint32_t len = 0;
    scanner->cur_layout_confirmed = !!buffer[len++];
    uint64_t state_cnt = 0;
    if (!read_varint(buffer, length, &len, &state_cnt) || state_cnt > length - len) {
        init_state(scanner);
        return;
    }
    array_clear(&scanner->lex_state);
    for (uint64_t i = 0; i < state_cnt; i++) {
        array_push(&scanner->lex_state, (LexState)buffer[len++]);
    }

    int64_t column = 0;
    uint64_t value = 0;
    while (len < length && read_varint(buffer, length, &len, &value)) {
        uint64_t zigzag = value >> 1;
        column += (zigzag & 1) ? -(int64_t)(zigzag >> 1) - 1 : (int64_t)(zigzag >> 1);
        array_push(&scanner->open_layout, (uint32_t)column | ((value & 1) ? LAYOUT_CONFIRMED_FLAG : 0));
    }
}

void *tree_sitter_agda_external_scanner_create() {
    Scanner *scanner = ts_calloc(1, sizeof(Scanner));
    init_state(scanner);
    return scanner;
}

void tree_sitter_agda_external_scanner_destroy(void *payload) {
    Scanner *scanner = (Scanner *)payload;
    array_delete(&scanner->lex_state);
    array_delete(&scanner->open_layout);
    ts_free(scanner);
}
