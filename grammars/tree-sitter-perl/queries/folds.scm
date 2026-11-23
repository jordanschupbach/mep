; Folds for tree-sitter-perl (upstream's queries/folds.scm, unchanged but
; for this comment): POD, comments, heredocs, subroutines, blocks, compound
; statements and anonymous arrays/hashes/subs.

(comment)+ @fold
(pod) @fold
(heredoc_content) @fold

; fold the block-typed package statements only
(package_statement (block)) @fold
(class_statement (block)) @fold

[(subroutine_declaration_statement)
 (method_declaration_statement)
 (conditional_statement)
 (loop_statement)
 (for_statement)
 (cstyle_for_statement)
 (block_statement)
 (defer_statement)
 (phaser_statement)] @fold

(try_statement (block) @fold)

(eval_expression (block) @fold)

(anonymous_subroutine_expression) @fold

[(anonymous_array_expression)
 (anonymous_hash_expression)] @fold
