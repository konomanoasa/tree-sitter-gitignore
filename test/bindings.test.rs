use konomanoasa_tree_sitter_gitignore as grammar;
use tree_sitter::{Parser, Query, QueryCursor, StreamingIterator};

#[test]
fn parses_source_and_exposes_node_types_and_highlights() {
  let source = "*.log\n!keep.log\n";
  let language = grammar::LANGUAGE.into();
  let mut parser = Parser::new();
  parser.set_language(&language).unwrap();
  assert_eq!(language.name(), Some("gitignore"));
  let tree = parser.parse(source, None).unwrap();
  let root = tree.root_node();
  assert_eq!(root.kind(), "document");
  assert_eq!(root.byte_range(), 0..source.len());
  assert!(!root.has_error());
  assert!(grammar::NODE_TYPES.contains("\"document\""));
  let query = Query::new(&language, grammar::HIGHLIGHTS_QUERY).unwrap();
  let mut cursor = QueryCursor::new();
  let mut captures = cursor.captures(&query, root, source.as_bytes());
  let mut actual = Vec::new();
  while let Some((matched, index)) = captures.next() {
    let capture = matched.captures()[*index];
    actual.push((
      query.capture_names()[capture.index as usize],
      capture.node.utf8_text(source.as_bytes()).unwrap(),
    ));
  }
  assert_eq!(
    actual,
    [
      ("character.special", "*"),
      ("string.special.path", ".log"),
      ("operator", "!"),
      ("string.special.path", "keep.log"),
    ]
  );
}
