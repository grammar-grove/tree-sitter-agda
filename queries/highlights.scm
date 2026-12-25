

;; Constants
(integer) @constant
(literal) @constant

;; Variables and Symbols

(typed_binding (atom (qid) @variable))
(untyped_binding) @variable
(typed_binding (expr) @type)

(id) @function
(bid) @function

(function_name (atom (qid) @function))
(field_name) @function


[(data_name) (record_name)] @constructor

; Set
(SetN) @type.builtin

; Universes with a level suffix, such as `Set₁`, `Set0` and `Setω`.
((qid) @type.builtin
  (#match? @type.builtin "^(Set|Prop)([₀-₉]+|[0-9]+|ω([₀-₉]+|[0-9]+)?)$"))


;; Imports and Module Declarations

"import"  @include

(module_name) @namespace

;; Pragmas and comments

(pragma) @constant.macro

(comment) @comment

;; Keywords
[
  "where"
  "data"
  "rewrite"
  "postulate"
  "public"
  "private"
  "tactic"
  "Prop"
  "quote"
  "renaming"
  "using"
  "to"
  "pattern"
  "open"
  "in"
  "hiding"
  "constructor"
  "abstract"
  "let"
  "field"
  "mutual"
  "module"
  "infix"
  "infixl"
  "infixr"
  "record"
  "forall"
  "∀"
  "->"
  "→"
  "\\"
  "λ"
  "..."
  "…"
] @keyword

;; Brackets

[
  "("
  ")"
  "{"
  "}"]
@punctuation.bracket
