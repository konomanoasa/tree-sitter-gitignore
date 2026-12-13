#include "tokens.h"
#include "tree_sitter/alloc.h"
#include "tree_sitter/parser.h"
#include <string.h>

#define NONE UINT32_MAX

enum Place { INSIDE, AT_START, AFTER_SLASH, SET_START };

typedef struct {
  uint32_t position, content_end, line_end;
  uint32_t next_end, plain;
  uint8_t kind, next, place, extendable;
} Scanner;

typedef char scanner_fits_inline_state[sizeof(Scanner) == 24 ? 1 : -1];

typedef struct {
  TSLexer *lexer;
  uint32_t position, colon, close;
  int32_t last;
} Cursor;

typedef struct {
  uint32_t kind, end;
} Item;

static bool undecodable(int32_t c) {
  return c < 0 || (c >= 0xd800 && c <= 0xdfff);
}

static bool literal_boundary(int32_t c) {
  return undecodable(c) ||
    c == '\\' ||
    c == '*' ||
    c == '?' ||
    c == '/' ||
    c == '[';
}

static bool emit(TSLexer *lexer, const bool *valid, enum Token token) {
  if (!valid[token]) return false;
  if (lexer->lookahead > 0x7f) lexer->advance(lexer, false);
  lexer->result_symbol = token;
  return true;
}

static enum Token
absent(const Scanner *s, enum Token missing, enum Token incomplete) {
  return s->extendable ? incomplete : missing;
}

static void advance(Scanner *s, TSLexer *lexer) {
  lexer->advance(lexer, false);
  s->position++;
}

static bool invalid_run(Scanner *s, TSLexer *lexer, const bool *valid) {
  do advance(s, lexer);
  while (undecodable(lexer->lookahead));
  lexer->mark_end(lexer);
  return emit(lexer, valid, INVALID_ENCODING);
}

static bool consume(
  Scanner *s,
  TSLexer *lexer,
  const bool *valid,
  enum Token token,
  uint32_t end
) {
  while (s->position < end) advance(s, lexer);
  lexer->mark_end(lexer);
  return emit(lexer, valid, token);
}

static bool
take(Scanner *s, TSLexer *lexer, const bool *valid, enum Token token) {
  return consume(s, lexer, valid, token, s->position + 1);
}

static bool text_run(
  Scanner *s,
  TSLexer *lexer,
  const bool *valid,
  enum Token token,
  uint32_t end
) {
  while (s->position < end && !undecodable(lexer->lookahead)) advance(s, lexer);
  lexer->mark_end(lexer);
  return emit(lexer, valid, token);
}

static Cursor cursor(const Scanner *s, TSLexer *lexer) {
  return (Cursor){lexer, s->position, NONE, NONE, 0};
}

static void step(Cursor *c) {
  const int32_t here = c->lexer->lookahead;
  if (here == ']' && c->close == NONE) {
    c->close = c->position;
    if (c->last == ':') c->colon = c->position - 1;
  }
  c->last = here;
  c->lexer->advance(c->lexer, false);
  c->position++;
}

static bool peek(const Scanner *s, const Cursor *c, int32_t ch) {
  return c->position < s->content_end && c->lexer->lookahead == ch;
}

static enum Token escape(const Scanner *s, Cursor *c) {
  if (c->position == s->content_end)
    return absent(s, ENDED_ESCAPE, INCOMPLETE_ESCAPE);
  if (undecodable(c->lexer->lookahead)) return ESCAPE_PREFIX;
  step(c);
  return ESCAPE;
}

static bool start_line(Scanner *s, TSLexer *lexer, const bool *valid) {
  if (lexer->eof(lexer)) return false;
  *s = (Scanner){
    .kind = lexer->lookahead == '#' ? COMMENT_START : PATTERN_START,
    .place = AT_START
  };
  uint32_t nul = NONE;
  uint32_t before_last = 0;
  int32_t last = 0;
  bool escaped = false;
  lexer->mark_end(lexer);
  while (!lexer->eof(lexer) && lexer->lookahead != '\n') {
    last = lexer->lookahead;
    before_last = s->content_end;
    if (last == 0 && nul == NONE) nul = s->position;
    if (nul == NONE && (last != ' ' || escaped || s->kind == COMMENT_START))
      s->content_end = s->position + 1;
    escaped = !escaped && last == '\\';
    advance(s, lexer);
  }
  s->extendable = nul == NONE && lexer->eof(lexer);
  s->line_end = s->position;
  if (last == '\r') {
    s->line_end--;
    s->content_end = before_last;
  }
  if (s->content_end == 0) s->kind = BLANK_START;
  s->position = 0;
  return emit(lexer, valid, (enum Token)s->kind);
}

static Item item(const Scanner *s, Cursor *c) {
  const int32_t first = c->lexer->lookahead;
  enum Token kind = SET_TEXT;
  step(c);
  if (undecodable(first)) kind = INVALID_ENCODING;
  else if (first == '\\') kind = escape(s, c);
  return (Item){kind, c->position};
}

static bool endpoint(Item a) {
  return a.kind == SET_TEXT || a.kind == ESCAPE;
}

static bool prepare_glob(Scanner *s, TSLexer *lexer, const bool *valid) {
  Cursor c = cursor(s, lexer);
  const int32_t first = lexer->lookahead;
  enum Place place = INSIDE;
  step(&c);
  s->next_end = c.position;
  if (undecodable(first)) s->next = INVALID_ENCODING;
  else if (first == '?') s->next = SINGLE_CHARACTER;
  else if (first == '/') {
    s->next = PATH_SEPARATOR;
    place = AFTER_SLASH;
  } else if (first == '\\') {
    if (peek(s, &c, '/')) place = AFTER_SLASH;
    s->next = escape(s, &c);
    s->next_end = c.position;
  } else if (first == '*') {
    const bool multiple = peek(s, &c, '*');
    while (peek(s, &c, '*')) step(&c);
    s->next_end = c.position;
    const bool tail = c.position == s->content_end && s->place == AFTER_SLASH;
    if (peek(s, &c, '\\')) step(&c);
    const bool component = s->place != INSIDE && (peek(s, &c, '/') || tail);
    s->next = multiple && component ? RECURSIVE_WILDCARD : WILDCARD;
  } else if (first == '[') {
    s->next = SET_OPEN;
    place = SET_START;
  } else {
    while (c.position < s->content_end && !literal_boundary(lexer->lookahead))
      step(&c);
    s->position = c.position;
    s->place = INSIDE;
    lexer->mark_end(lexer);
    return emit(lexer, valid, GLOB_LITERAL);
  }
  s->place = place;
  return emit(lexer, valid, GLOB_START);
}

static bool set_ends(const Scanner *s, const Cursor *c) {
  return c->position == s->content_end || c->lexer->lookahead == ']';
}

static bool set_piece(Scanner *s, TSLexer *lexer, const bool *valid) {
  Cursor c = cursor(s, lexer);
  const uint32_t start = s->position;
  uint32_t class = NONE;
  if (start == s->content_end)
    return emit(
      lexer,
      valid,
      absent(s, MISSING_SET_CLOSE, INCOMPLETE_SET_CLOSE)
    );
  if (lexer->lookahead == ']' && s->place != SET_START)
    return take(s, lexer, valid, SET_CLOSE);
  s->place = INSIDE;
  s->next = SET_TEXT;
  s->next_end = start;
  do {
    const uint32_t here = c.position;
    const bool opening = lexer->lookahead == '[' && here >= s->plain;
    const Item current = item(s, &c);
    if (opening && class == NONE && peek(s, &c, ':')) {
      class = here;
      c.close = NONE;
    }
    uint32_t end = current.end;
    bool last = false;
    if (endpoint(current) && peek(s, &c, '-')) {
      step(&c);
      end = c.position;
      last = true;
      if (!set_ends(s, &c) && endpoint(item(s, &c))) {
        if (here == start) s->next = RANGE_CHARACTER;
        break;
      }
    }
    if (current.kind != SET_TEXT) {
      if (here != start) break;
      s->next = current.kind;
      end = current.end;
      last = true;
    }
    s->next_end = end;
    if (last) break;
  } while (!set_ends(s, &c));
  if (class != NONE) {
    while (c.close == NONE && c.position < s->content_end) step(&c);
    if (c.colon == NONE || c.colon == class + 1) s->plain = c.close;
    else if (class != start) s->next_end = class;
    else {
      s->next = CLASS_OPEN;
      s->next_end = c.colon;
    }
  }
  return emit(lexer, valid, SET_ITEM_START);
}

static bool class_piece(Scanner *s, TSLexer *lexer, const bool *valid) {
  if (valid[COMPOUND_OPEN]) return take(s, lexer, valid, COMPOUND_OPEN);
  if (valid[CLASS_OPEN]) return take(s, lexer, valid, CLASS_OPEN);
  if (s->position < s->next_end)
    return text_run(s, lexer, valid, CLASS_NAME, s->next_end);
  if (s->position == s->next_end) return take(s, lexer, valid, CLASS_CLOSE);
  return take(s, lexer, valid, COMPOUND_CLOSE);
}

static bool end_line(Scanner *s, TSLexer *lexer, const bool *valid) {
  const bool eof = lexer->eof(lexer);
  if (lexer->lookahead == '\r') {
    advance(s, lexer);
    if (lexer->eof(lexer)) {
      lexer->mark_end(lexer);
      return emit(lexer, valid, TRAILING_CARRIAGE_RETURN);
    }
  }
  if (!eof) advance(s, lexer);
  lexer->mark_end(lexer);
  *s = (Scanner){0};
  return emit(lexer, valid, eof ? END_OF_FILE : LINE_ENDING);
}

static bool scan(Scanner *s, TSLexer *lexer, const bool *valid) {
  if (valid[ERROR_SENTINEL]) return false;
  if (valid[BLANK_START] || valid[COMMENT_START] || valid[PATTERN_START])
    return start_line(s, lexer, valid);
  lexer->mark_end(lexer);
  const int32_t c = lexer->lookahead;
  if (valid[INVALID_ENCODING] && undecodable(c))
    return invalid_run(s, lexer, valid);
  if (valid[RANGE_OPERATOR] && s->next == RANGE_CHARACTER)
    return take(s, lexer, valid, RANGE_OPERATOR);
  if (valid[SET_NEGATION] && (c == '!' || c == '^'))
    return take(s, lexer, valid, SET_NEGATION);
  if (
    valid[SET_ITEM_START] ||
    valid[SET_CLOSE] ||
    valid[MISSING_SET_CLOSE] ||
    valid[INCOMPLETE_SET_CLOSE]
  )
    return set_piece(s, lexer, valid);
  if (s->position >= s->line_end) return end_line(s, lexer, valid);
  if (valid[IGNORED_TEXT])
    return text_run(s, lexer, valid, IGNORED_TEXT, s->line_end);
  if (c == 0) return emit(lexer, valid, IGNORED_START);
  if (s->position >= s->content_end) {
    while (s->position < s->line_end && lexer->lookahead == ' ')
      advance(s, lexer);
    lexer->mark_end(lexer);
    return emit(lexer, valid, TRAILING_SPACE);
  }
  if (valid[COMMENT_MARKER]) return take(s, lexer, valid, COMMENT_MARKER);
  if (valid[COMMENT_TEXT])
    return text_run(s, lexer, valid, COMMENT_TEXT, s->content_end);
  if (valid[NEGATION] && c == '!') return take(s, lexer, valid, NEGATION);
  if (valid[GLOB_START]) return prepare_glob(s, lexer, valid);
  if (s->next == CLASS_OPEN) return class_piece(s, lexer, valid);
  if (s->next == RANGE_CHARACTER) {
    const bool escaped = c == '\\';
    return consume(
      s,
      lexer,
      valid,
      escaped ? ESCAPE : RANGE_CHARACTER,
      s->position + (escaped ? 2 : 1)
    );
  }
  return consume(s, lexer, valid, (enum Token)s->next, s->next_end);
}

void *tree_sitter_gitignore_external_scanner_create(void) {
  return ts_calloc(1, sizeof(Scanner));
}

void tree_sitter_gitignore_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned
tree_sitter_gitignore_external_scanner_serialize(void *payload, char *buffer) {
  if (payload == NULL) return 0;
  memcpy(buffer, payload, sizeof(Scanner));
  return sizeof(Scanner);
}

void tree_sitter_gitignore_external_scanner_deserialize(
  void *payload,
  const char *buffer,
  unsigned length
) {
  if (payload == NULL) return;
  memset(payload, 0, sizeof(Scanner));
  if (length == sizeof(Scanner)) memcpy(payload, buffer, length);
}

bool tree_sitter_gitignore_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  if (payload == NULL) return false;
  Scanner next = *(Scanner *)payload;
  if (!scan(&next, lexer, valid)) return false;
  *(Scanner *)payload = next;
  return true;
}
