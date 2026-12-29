import assert from "node:assert/strict";
import { test } from "node:test";
import { issues } from "./support/cst.js";
import {
  applyEdits,
  assertIncrementalEqualsFresh,
  parse,
} from "./support/parser.js";

test("ordinary sets and stars retain one leaf per member unless the stars are recursive", () => {
  for (const { source, expected } of [
    {
      source: "abc[xyz]*",
      expected: [
        ["glob_literal", 0, 3],
        ["set_text", 4, 5],
        ["set_text", 5, 6],
        ["set_text", 6, 7],
        ["wildcard", 8, 9],
      ],
    },
    {
      source: "a/***/b",
      expected: [
        ["glob_literal", 0, 1],
        ["recursive_wildcard", 2, 5],
        ["glob_literal", 6, 7],
      ],
    },
    {
      source: "a/x***/b",
      expected: [
        ["glob_literal", 0, 1],
        ["glob_literal", 2, 3],
        ["wildcard", 3, 4],
        ["wildcard", 4, 5],
        ["wildcard", 5, 6],
        ["glob_literal", 7, 8],
      ],
    },
  ]) {
    const tree = parse(source);
    assert.deepEqual(issues(tree), []);
    assert.deepEqual(
      tree
        .filter(({ kind }) =>
          [
            "glob_literal",
            "set_text",
            "wildcard",
            "recursive_wildcard",
          ].includes(kind),
        )
        .map(({ kind, start, end }) => [kind, start, end]),
      expected,
      source,
    );
  }
});

const escapedSeparatorHistories = [
  {
    name: "change the escaped slash before double asterisk",
    source: "x\\/**/b",
    edits: [
      { byte: 2, deleteBytes: 1, insert: "a" },
      { byte: 2, deleteBytes: 1, insert: "/" },
      { byte: 1, deleteBytes: 1, insert: "" },
      { byte: 1, deleteBytes: 0, insert: "\\" },
    ],
    expected: [
      ["wildcard", "wildcard"],
      ["recursive_wildcard"],
      ["recursive_wildcard"],
      ["recursive_wildcard"],
    ],
  },
  {
    name: "change the escaped slash after double asterisk",
    source: "x/**b",
    edits: [
      { byte: 4, deleteBytes: 0, insert: "\\/" },
      { byte: 5, deleteBytes: 1, insert: "a" },
      { byte: 5, deleteBytes: 1, insert: "/" },
      { byte: 4, deleteBytes: 1, insert: "" },
    ],
    expected: [
      ["recursive_wildcard"],
      ["wildcard", "wildcard"],
      ["recursive_wildcard"],
      ["recursive_wildcard"],
    ],
  },
  {
    name: "change backslash parity before the following slash",
    source: "x/**\\/b",
    edits: [
      { byte: 4, deleteBytes: 0, insert: "\\" },
      { byte: 4, deleteBytes: 1, insert: "" },
    ],
    expected: [["wildcard", "wildcard"], ["recursive_wildcard"]],
  },
  {
    name: "extend and restore the double asterisk run",
    source: "x\\/**\\/b",
    edits: [
      { byte: 3, deleteBytes: 0, insert: "*" },
      { byte: 3, deleteBytes: 1, insert: "" },
    ],
    expected: [["recursive_wildcard"], ["recursive_wildcard"]],
  },
];
for (const { name, source, edits, expected } of escapedSeparatorHistories) {
  test(`gitignore: ${name}`, () => {
    for (let length = 1; length <= edits.length; length++) {
      const history = edits.slice(0, length);
      const incremental = assertIncrementalEqualsFresh(
        source,
        history,
        applyEdits(source, history),
      );
      assert.deepEqual(issues(incremental), []);
      assert.deepEqual(
        incremental
          .filter(
            ({ kind }) => kind === "wildcard" || kind === "recursive_wildcard",
          )
          .map(({ kind }) => kind),
        expected[length - 1],
      );
    }
  });
}
