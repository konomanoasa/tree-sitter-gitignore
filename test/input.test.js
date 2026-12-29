import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-gitignore";
import Parser from "tree-sitter";
import { issues } from "./support/cst.js";
import { parse } from "./support/parser.js";

function owners(nodes) {
  return nodes
    .filter(({ kind }) => kind === "syntax_issue")
    .map(({ parent }) => nodes[parent].kind);
}

const encodingCases = [
  [
    "decode failure inside ignored suffix remains visible",
    Buffer.from([97, 0, 255, 98]),
    [["invalid_syntax", "invalid_encoding", 2, 3]],
    ["ignored_suffix"],
  ],
  [
    "decode failure within literal",
    Buffer.from([97, 255, 98]),
    [["invalid_syntax", "invalid_encoding", 1, 2]],
    ["pattern"],
  ],
  [
    "decode failure within comment",
    Buffer.from([35, 255, 98]),
    [["invalid_syntax", "invalid_encoding", 1, 2]],
    ["comment"],
  ],
  [
    "decode failure after escape",
    Buffer.from([92, 255, 98]),
    [["invalid_syntax", "invalid_encoding", 1, 2]],
    ["pattern"],
  ],
  [
    "decode failure stays inside the character set",
    Buffer.from([91, 97, 255, 93]),
    [["invalid_syntax", "invalid_encoding", 2, 3]],
    ["character_set"],
  ],
  [
    "consecutive decode failures form one pattern issue",
    Buffer.from([97, 255, 254, 128, 98]),
    [["invalid_syntax", "invalid_encoding", 1, 4]],
    ["pattern"],
  ],
  [
    "consecutive decode failures stop before the comment line ending",
    Buffer.from([35, 255, 254, 13, 10, 97]),
    [["invalid_syntax", "invalid_encoding", 1, 3]],
    ["comment"],
  ],
  [
    "consecutive decode failures stop before the set close",
    Buffer.from([91, 97, 255, 254, 93]),
    [["invalid_syntax", "invalid_encoding", 2, 4]],
    ["character_set"],
  ],
  [
    "consecutive decode failures stop before the class close",
    Buffer.from([91, 91, 58, 100, 255, 254, 58, 93, 93]),
    [["invalid_syntax", "invalid_encoding", 4, 6]],
    ["character_class"],
  ],
  [
    "consecutive decode failures in an ignored suffix remain one issue",
    Buffer.from([97, 0, 255, 254, 98]),
    [["invalid_syntax", "invalid_encoding", 2, 4]],
    ["ignored_suffix"],
  ],
  [
    "a backslash before consecutive decode failures adds no escape issue",
    Buffer.from([92, 255, 254, 98]),
    [["invalid_syntax", "invalid_encoding", 1, 3]],
    ["pattern"],
  ],
  [
    "a set backslash before consecutive decode failures adds no escape issue",
    Buffer.from([91, 92, 255, 254, 93]),
    [["invalid_syntax", "invalid_encoding", 2, 4]],
    ["character_set"],
  ],
  [
    "a truncated UTF-8 sequence at EOF is an invalid encoding run",
    Buffer.from([97, 226, 130]),
    [["invalid_syntax", "invalid_encoding", 1, 3]],
    ["pattern"],
  ],
  [
    "a decoded replacement character separates invalid encoding runs",
    Buffer.from([255, 254, 239, 191, 189, 128, 129]),
    [
      ["invalid_syntax", "invalid_encoding", 0, 2],
      ["invalid_syntax", "invalid_encoding", 5, 7],
    ],
    ["pattern", "pattern"],
  ],
  [
    "NUL separates decode failures owned by a pattern and its ignored suffix",
    Buffer.from([255, 254, 0, 128, 129]),
    [
      ["invalid_syntax", "invalid_encoding", 0, 2],
      ["invalid_syntax", "invalid_encoding", 3, 5],
    ],
    ["pattern", "ignored_suffix"],
  ],
  [
    "decode failures and a missing set close are independent at EOF",
    Buffer.from([91, 255, 254]),
    [
      ["invalid_syntax", "invalid_encoding", 1, 3],
      ["incomplete_syntax", "missing_set_close", 3, 3],
    ],
    ["character_set", "character_set"],
  ],
];
for (const [name, source, expected, owner] of encodingCases) {
  test(`gitignore: ${name}`, () => {
    const tree = parse(source);
    assert.deepEqual(issues(tree), expected);
    assert.deepEqual(owners(tree), owner);
    for (const node of tree.filter(({ kind }) => kind === "syntax_issue"))
      assert.equal(node.field, "issue");
  });
}

function terminals(node) {
  return node.childCount
    ? node.children.flatMap(terminals)
    : [[node.type, node.startIndex, node.endIndex]];
}

for (const { name, source, expected } of [
  {
    name: "one comment body",
    source: "#a日本😀éz\n",
    expected: [
      ["comment_marker", 0, 1],
      ["comment_text", 1, 8],
      ["line_ending", 8, 9],
    ],
  },
  {
    name: "a glob literal",
    source: "a😀b",
    expected: [["glob_literal", 0, 4]],
  },
  {
    name: "an escaped character",
    source: "\\😀b",
    expected: [
      ["escape", 0, 3],
      ["glob_literal", 3, 4],
    ],
  },
  {
    name: "set characters and range endpoints",
    source: "[😀a-😁]",
    expected: [
      ["set_open", 0, 1],
      ["set_text", 1, 3],
      ["range_character", 3, 4],
      ["range_operator", 4, 5],
      ["range_character", 5, 7],
      ["set_close", 7, 8],
    ],
  },
  {
    name: "a class name and its decode failures",
    source: "[[:😀\ud83d\ud83d:]]",
    expected: [
      ["set_open", 0, 1],
      ["[", 1, 2],
      [":", 2, 3],
      ["class_name", 3, 5],
      ["invalid_encoding", 5, 7],
      [":", 7, 8],
      ["]", 8, 9],
      ["set_close", 9, 10],
    ],
  },
  {
    name: "glob literals between decode failures",
    source: "a\ude00\ud83d😀b\ud83d",
    expected: [
      ["glob_literal", 0, 1],
      ["invalid_encoding", 1, 3],
      ["glob_literal", 3, 6],
      ["invalid_encoding", 6, 7],
    ],
  },
  {
    name: "a set character after decode failures",
    source: "[\\\ud83d\ud83d😀]",
    expected: [
      ["set_open", 0, 1],
      ["invalid_encoding", 2, 4],
      ["set_text", 4, 6],
      ["set_close", 6, 7],
    ],
  },
  {
    name: "ignored text after NUL",
    source: "a\0😀\ud83d",
    expected: [
      ["glob_literal", 0, 1],
      ["ignored_text", 1, 4],
      ["invalid_encoding", 4, 5],
    ],
  },
]) {
  for (const bufferSize of [2, 3]) {
    test(`gitignore: UTF-16 input with bufferSize ${bufferSize} preserves ${name}`, () => {
      const parser = new Parser();
      parser.setLanguage(language);
      const { rootNode } = parser.parse(source, null, { bufferSize });
      assert.equal(rootNode.hasError, false);
      assert.deepEqual(terminals(rootNode), expected);
    });
  }
}
