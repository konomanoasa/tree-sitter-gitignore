#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/tree_sitter/parser.h"

#ifdef TREE_SITTER_REUSE_ALLOCATOR
static size_t reuse_live_allocations;
static bool reuse_fail_next_calloc;

static void *reuse_calloc(size_t count, size_t size) {
  if (reuse_fail_next_calloc) {
    reuse_fail_next_calloc = false;
    return NULL;
  }
  void *result = calloc(count, size);
  if (result != NULL) {
    reuse_live_allocations += 1;
  }
  return result;
}

static void reuse_free(void *allocation) {
  if (allocation != NULL) {
    assert(reuse_live_allocations > 0);
    reuse_live_allocations -= 1;
  }
  free(allocation);
}

void *(*ts_current_calloc)(size_t, size_t) = reuse_calloc;
void (*ts_current_free)(void *) = reuse_free;
#endif

struct MockLexer {
  TSLexer lexer;
  const int32_t *input;
  size_t length;
  size_t offset;
  size_t mark;
};

static void mock_advance(TSLexer *lexer, bool skip) {
  (void)skip;
  struct MockLexer *mock = (struct MockLexer *)lexer;
  if (mock->offset < mock->length) {
    mock->offset += 1;
  }
  lexer->lookahead =
    mock->offset < mock->length ? mock->input[mock->offset] : 0;
}

static void mock_mark_end(TSLexer *lexer) {
  struct MockLexer *mock = (struct MockLexer *)lexer;
  mock->mark = mock->offset;
}

static bool mock_eof(const TSLexer *lexer) {
  const struct MockLexer *mock = (const struct MockLexer *)lexer;
  return mock->offset == mock->length;
}

static void
init_mock_lexer(struct MockLexer *mock, const int32_t *input, size_t length) {
  *mock = (struct MockLexer){
    .lexer =
      {
        .lookahead = length == 0 ? 0 : input[0],
        .result_symbol = UINT16_MAX,
        .advance = mock_advance,
        .mark_end = mock_mark_end,
        .eof = mock_eof,
      },
    .input = input,
    .length = length,
    .mark = SIZE_MAX,
  };
}

#include "../src/scanner.c"

struct TokenCase {
  enum Token token;
  size_t start;
  size_t end;
};

static Scanner scan_restored_tokens(
  const int32_t *input,
  size_t length,
  const struct TokenCase *cases,
  size_t case_count
) {
  Scanner scanner = {0};
  for (size_t index = 0; index < case_count; index += 1) {
    const struct TokenCase *expected = &cases[index];
    bool valid_symbols[TOKEN_COUNT] = {false};
    valid_symbols[expected->token] = true;
    struct MockLexer mock;
    init_mock_lexer(&mock, input + expected->start, length - expected->start);
    assert(tree_sitter_gitignore_external_scanner_scan(
      &scanner,
      &mock.lexer,
      valid_symbols
    ));
    assert(mock.lexer.result_symbol == expected->token);
    assert(mock.mark == expected->end - expected->start);
    char buffer[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    const unsigned serialized =
      tree_sitter_gitignore_external_scanner_serialize(&scanner, buffer);
    Scanner restored = {0};
    tree_sitter_gitignore_external_scanner_deserialize(
      &restored,
      buffer,
      serialized
    );
    scanner = restored;
  }
  return scanner;
}

static void test_lifecycle_and_serialization_round_trip(void) {
  Scanner *scanner = tree_sitter_gitignore_external_scanner_create();
  assert(scanner != NULL);
  const Scanner initial = {0};
  assert(memcmp(scanner, &initial, sizeof(initial)) == 0);
  const Scanner expected = {
    .position = 1,
    .content_end = UINT32_MAX,
    .line_end = 65536,
    .next_end = 65535,
    .kind = COMMENT_START,
  };
  *scanner = expected;
  enum { GUARD_SIZE = 1, GUARD_BYTE = 0x5a };
  char buffer[TREE_SITTER_SERIALIZATION_BUFFER_SIZE + 2 * GUARD_SIZE];
  memset(buffer, GUARD_BYTE, sizeof(buffer));
  const unsigned length = tree_sitter_gitignore_external_scanner_serialize(
    scanner,
    buffer + GUARD_SIZE
  );
  assert(length == sizeof(Scanner));
  assert(length <= TREE_SITTER_SERIALIZATION_BUFFER_SIZE);
  assert(buffer[0] == GUARD_BYTE);
  for (size_t index = length + GUARD_SIZE; index < sizeof(buffer); index += 1) {
    assert(buffer[index] == GUARD_BYTE);
  }
  tree_sitter_gitignore_external_scanner_deserialize(scanner, NULL, 0);
  assert(memcmp(scanner, &initial, sizeof(initial)) == 0);
  tree_sitter_gitignore_external_scanner_deserialize(
    scanner,
    buffer + GUARD_SIZE,
    length
  );
  assert(memcmp(scanner, &expected, sizeof(expected)) == 0);
  tree_sitter_gitignore_external_scanner_deserialize(
    scanner,
    buffer + GUARD_SIZE,
    length - 1
  );
  assert(memcmp(scanner, &initial, sizeof(initial)) == 0);
  tree_sitter_gitignore_external_scanner_destroy(scanner);
}

static void test_disabled_and_recovery_scans_preserve_state(void) {
  const int32_t input[] = {'a', '=', 'b'};
  for (unsigned recovery = 0; recovery <= 1; recovery += 1) {
    bool valid_symbols[TOKEN_COUNT] = {false};
    for (unsigned symbol = 0; symbol <= ERROR_SENTINEL; symbol += 1) {
      valid_symbols[symbol] = recovery != 0;
    }
    Scanner scanner = {0};
    const Scanner expected = scanner;
    struct MockLexer mock;
    init_mock_lexer(&mock, input, sizeof(input) / sizeof(input[0]));
    assert(!tree_sitter_gitignore_external_scanner_scan(
      &scanner,
      &mock.lexer,
      valid_symbols
    ));
    assert(memcmp(&scanner, &expected, sizeof(expected)) == 0);
  }
}

static void test_restored_comment_state_preserves_token_ranges(void) {
  const int32_t input[] = {'#', 'a', 0};
  const size_t length = sizeof(input) / sizeof(input[0]);
  const struct TokenCase cases[] = {
    {COMMENT_START, 0, 0},
    {COMMENT_MARKER, 0, 1},
    {COMMENT_TEXT, 1, 2},
    {IGNORED_START, 2, 2},
    {IGNORED_TEXT, 2, 3},
    {END_OF_FILE, 3, 3},
  };
  const Scanner scanner = scan_restored_tokens(
    input,
    length,
    cases,
    sizeof(cases) / sizeof(cases[0])
  );
  const Scanner cleared = {0};
  assert(memcmp(&scanner, &cleared, sizeof(scanner)) == 0);
}

static void test_restored_glob_state_preserves_token_ranges(void) {
  const int32_t input[] =
    {'[', '^', 'a', ']', '[', '[', ':', 'd', ':', ']', ']', '['};
  const size_t length = sizeof(input) / sizeof(input[0]);
  const struct TokenCase cases[] = {
    {PATTERN_START, 0, 0},
    {GLOB_START, 0, 0},
    {SET_OPEN, 0, 1},
    {SET_NEGATION, 1, 2},
    {SET_ITEM_START, 2, 2},
    {SET_TEXT, 2, 3},
    {SET_CLOSE, 3, 4},
    {GLOB_START, 4, 4},
    {SET_OPEN, 4, 5},
    {SET_ITEM_START, 5, 5},
    {COMPOUND_OPEN, 5, 6},
    {CLASS_OPEN, 6, 7},
    {CLASS_NAME, 7, 8},
    {CLASS_CLOSE, 8, 9},
    {COMPOUND_CLOSE, 9, 10},
    {SET_CLOSE, 10, 11},
    {GLOB_START, 11, 11},
    {SET_OPEN, 11, 12},
    {INCOMPLETE_SET_CLOSE, 12, 12},
    {END_OF_FILE, 12, 12},
  };
  const Scanner scanner = scan_restored_tokens(
    input,
    length,
    cases,
    sizeof(cases) / sizeof(cases[0])
  );
  const Scanner cleared = {0};
  assert(memcmp(&scanner, &cleared, sizeof(scanner)) == 0);
}

#ifdef TREE_SITTER_REUSE_ALLOCATOR
static void test_reuse_allocator_failure_and_cleanup(void) {
  assert(reuse_live_allocations == 0);
  reuse_fail_next_calloc = true;
  assert(tree_sitter_gitignore_external_scanner_create() == NULL);
  assert(!reuse_fail_next_calloc);
  void *scanner = tree_sitter_gitignore_external_scanner_create();
  assert(scanner != NULL);
  assert(reuse_live_allocations == 1);
  tree_sitter_gitignore_external_scanner_destroy(scanner);
  assert(reuse_live_allocations == 0);
}
#endif

static void test_null_payload_is_safe_after_allocation_failure(void) {
  const int32_t input[] = {'a'};
  struct MockLexer mock;
  init_mock_lexer(&mock, input, 1);
  bool valid[TOKEN_COUNT] = {false};
  valid[PATTERN_START] = true;
  char buffer[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  assert(tree_sitter_gitignore_external_scanner_serialize(NULL, buffer) == 0);
  tree_sitter_gitignore_external_scanner_deserialize(NULL, NULL, 0);
  assert(
    !tree_sitter_gitignore_external_scanner_scan(NULL, &mock.lexer, valid)
  );
  tree_sitter_gitignore_external_scanner_destroy(NULL);
}

static void test_line_end_discards_state_after_missing_set_close(void) {
  const int32_t input[][4] =
    {{'[', 'a'}, {'[', 'a', '\n'}, {'[', 'a', '\r', '\n'}};
  const size_t lengths[] = {2, 3, 4};
  for (size_t i = 0; i < 3; i++) {
    const struct TokenCase cases[] = {
      {PATTERN_START, 0, 0},
      {GLOB_START, 0, 0},
      {SET_OPEN, 0, 1},
      {SET_ITEM_START, 1, 1},
      {SET_TEXT, 1, 2},
      {i == 0 ? INCOMPLETE_SET_CLOSE : MISSING_SET_CLOSE, 2, 2},
      {i == 0 ? END_OF_FILE : LINE_ENDING, 2, lengths[i]},
    };
    const Scanner scanner = scan_restored_tokens(
      input[i],
      lengths[i],
      cases,
      sizeof(cases) / sizeof(cases[0])
    );
    const Scanner cleared = {0};
    assert(memcmp(&scanner, &cleared, sizeof(scanner)) == 0);
  }
}

static void
test_final_carriage_return_is_retained_before_state_is_cleared(void) {
  const int32_t input[] = {'*', '\r'};
  const struct TokenCase cases[] = {
    {PATTERN_START, 0, 0},
    {GLOB_START, 0, 0},
    {WILDCARD, 0, 1},
    {TRAILING_CARRIAGE_RETURN, 1, 2},
    {END_OF_FILE, 2, 2},
  };
  const Scanner scanner =
    scan_restored_tokens(input, 2, cases, sizeof(cases) / sizeof(cases[0]));
  const Scanner cleared = {0};
  assert(memcmp(&scanner, &cleared, sizeof(scanner)) == 0);
}

static void test_members_and_nonrecursive_stars(void) {
  const int32_t input[] = {'[', 'a', 'b', ']', '*', '*', '*'};
  const struct TokenCase cases[] = {
    {PATTERN_START, 0, 0},
    {GLOB_START, 0, 0},
    {SET_OPEN, 0, 1},
    {SET_ITEM_START, 1, 1},
    {SET_TEXT, 1, 2},
    {SET_ITEM_START, 2, 2},
    {SET_TEXT, 2, 3},
    {SET_CLOSE, 3, 4},
    {GLOB_START, 4, 4},
    {WILDCARD, 4, 5},
    {GLOB_START, 5, 5},
    {WILDCARD, 5, 6},
    {GLOB_START, 6, 6},
    {WILDCARD, 6, 7},
    {END_OF_FILE, 7, 7},
  };
  scan_restored_tokens(
    input,
    sizeof(input) / sizeof(input[0]),
    cases,
    sizeof(cases) / sizeof(cases[0])
  );
}

int main(void) {
  test_members_and_nonrecursive_stars();
  test_line_end_discards_state_after_missing_set_close();
  test_final_carriage_return_is_retained_before_state_is_cleared();
  test_null_payload_is_safe_after_allocation_failure();
  test_lifecycle_and_serialization_round_trip();
  test_disabled_and_recovery_scans_preserve_state();
  test_restored_comment_state_preserves_token_ranges();
  test_restored_glob_state_preserves_token_ranges();
#ifdef TREE_SITTER_REUSE_ALLOCATOR
  test_reuse_allocator_failure_and_cleanup();
#endif
  return 0;
}
