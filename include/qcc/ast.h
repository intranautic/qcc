#ifndef AST_H_
#define AST_H_

#include <stddef.h>

#include "qcc/symbol.h"
#include "qcc/token.h"
#include "qcc/type.h"

typedef struct node Node;

typedef struct asm_operand {
  char *name;       /* optional symbolic operand name, owned */
  char *constraint; /* decoded constraint string, owned */
  Node *expr;       /* operand expression, owned by the parser registry */
} AsmOperand;

typedef struct asm_stmt {
  char *tmpl;       /* decoded instruction template, owned */
  AsmOperand *outputs;
  size_t noutputs;
  AsmOperand *inputs;
  size_t ninputs;
  char **clobbers;  /* decoded clobber strings, owned */
  size_t nclobbers;
  int is_volatile;
} AsmStmt;

struct node {
  enum {
    // root node
    NODE_PROGRAM,
    // type node
    NODE_TYPE,
    // expr arithmetic
    NODE_BINARY,
    NODE_UNARY,
    NODE_POSTFIX,
    // expr operation
    NODE_ASSIGN,
    NODE_ACCESS,
    NODE_CALL,
    NODE_SUBSCRIPT,
    NODE_TYPECAST,
    NODE_SIZEOF,
    // conditional
    NODE_TERNARY,
    // primary expressions
    NODE_CONST,
    NODE_STRING,
    NODE_IDENT,
    // statement
    NODE_LABEL,
    NODE_BLOCK,
    NODE_NULL,
    NODE_EXPR,
    NODE_IF,
    NODE_ELSE,
    NODE_WHILE,
    NODE_FOR,
    NODE_DO,
    NODE_SWITCH,
    NODE_CASE,
    NODE_DEFAULT,
    NODE_GOTO,
    NODE_CONTINUE,
    NODE_BREAK,
    NODE_RETURN,
    NODE_ASM,
    // declarations
    NODE_DECL,
    NODE_ENUM,
    NODE_STRUCT,
    NODE_UNION,
    NODE_ARRAY,
    NODE_VARIABLE,
    NODE_FUNCTION,
    // initializer
    NODE_INITIALIZER,
    // whole translation unit (6.9)
    NODE_TRANSLATION_UNIT,
    // object declaration (6.7, 6.7.8)
    NODE_OBJECT,
    // function declaration without a body (6.7.5.3, 6.9.1)
    NODE_PROTOTYPE
  } kind;
  union {
    // expr
    struct {
      const Token *op;
      Node *lhs;
      Node *rhs;
    } e;
    // function call
    struct {
      Node *name;
      Node *args;
    } f;
    // constant value (no symbol)
    struct {
      Type *type;
      const Token *value;
    } v;
    // control
    struct {
      Node *cond;
      Node *ifnode;
      Node *elnode;
    } c;
    // symbol
    struct {
      Symbol *symbol;
      Node *body;
    } s;
    // declarator
    struct {
      const Token *spec;
      void *init; // TODO: initializer list parsing
    } d;
    // NODE_TRANSLATION_UNIT: `body` is the first external declaration
    // NODE_OBJECT: `init` is the optional scalar initializer (6.7.8)
    // NODE_PROTOTYPE / NODE_FUNCTION: `params` is the parameter list and
    // `body` is the compound statement of a definition (6.8.2, 6.9.1)
    struct {
      const Token *name;
      Node *params;
      Node *body;
      Node *init;
    } decl;
    // member access
    struct {
      const Token *op;
      Node *object;
      const Token *member;
    } access;
    // initializer list / element
    struct {
      Node *elements;
      Node *designators;
      Node *value;
    } init;
    // NODE_FOR
    struct {
      Node *init;
      Node *cond;
      Node *step;
      Node *body;
    } loop;
    // NODE_IDENT
    struct {
      const Token *name;
    } ident;
    AsmStmt *asmstmt;
    const Token *label;
  };
  /* physical span of the construct, 1-based, 0 when unknown */
  int line;
  int column;
  int end_line;
  int end_column;
  /* borrowed source the construct was spelled in, for diagnostics */
  Source *origin;
  /* next sibling in an ordered list; a node belongs to at most one list */
  Node *next;

  /*
   * Semantic annotations.  They are borrowed references: a type is a canonical
   * predicate type or a type owned by the translation unit, a symbol is owned
   * by the symbol table.
   *
   * The parser fills `type` on declaration nodes (NODE_OBJECT,
   * NODE_PROTOTYPE, NODE_FUNCTION and parameters): a predicate type, a
   * parser-built chain borrowed until the checker adopts it into the unit,
   * or an already-adopted function type.  On every other node `type` is NULL
   * until semantics_check() fills it.  `operand_type` and `storage_class`
   * are parser-filled as noted below; `symbol`, `binding_id`, `sem_flags`
   * and `sem_op` are filled in by semantics_check().
   */
  Type *type;         /* type of the construct; parser-built on
                         declaration nodes, NULL before checking on the
                         rest */
  Type *operand_type; /* NODE_SIZEOF: type-name operand the parser built,
                         NULL when e.lhs holds the operand expression */
  int storage_class;  /* declaration storage: 1 static, 2 extern, 0 auto;
                         parser-filled on declaration nodes */
  Symbol *symbol;     /* binding a declaration or identifier refers to */
  int binding_id;     /* stable binding id, 0 when the node binds nothing */
  unsigned sem_flags; /* SEM_* */
  const char *sem_op; /* operator name, e.g. "add"; NULL when unused */
  /* conversion trailers resolved by semantics: the value produced by this
     node is converted to conv_type (or tested as a boolean).  op_type is
     the C computation/common type for binary, compound assignment and
     increment nodes.  All are borrowed type references. */
  Type *conv_type;
  Type *op_type;
  unsigned char conv_kind; /* SEM_CONV_* */
};

typedef enum {
  SEM_CONV_NONE = 0,
  SEM_CONV_VALUE = 1, /* convert value to conv_type */
  SEM_CONV_TRUTH = 2  /* convert value to 0/1 truth value */
} SemConv;

/* sem_flags bits */
#define SEM_LVALUE (1u << 0)     /* identifier designates an object */
#define SEM_PARAMETER (1u << 1)  /* declaration of a function parameter */
#define SEM_TENTATIVE (1u << 2)  /* tentative definition (6.9.2p2) */
#define SEM_DEFINED (1u << 3)    /* has an initializer or a function body */
#define SEM_DESIGNATOR (1u << 4) /* identifier designates a function */

/* printed name of a node kind, never NULL */
const char *ast_kindname(int kind);

/* recursively dump a tree or a sibling list */
void ast_dump(Node *root, int depth);

/*
 * Recursively destroy a tree that is NOT owned by a parser registry, that is
 * one built by hand or detached from it.  Nodes produced by `parser_run` are
 * owned by the parser and must be released with `ast_destroy_all`.
 */
void ast_destroy(Node *root);

/*
 * Destroy a flat registration array: every entry is freed exactly once and no
 * entry is followed.  A node owns nothing but itself, its children are
 * separate entries of the same array and its tokens are borrowed from the
 * lexer, so this releases a whole tree, complete or partial.
 */
void ast_destroy_all(Node **nodes, size_t count);

/* premature optimization on ast */
void ast_fold(Node *root);
#endif // AST_H_
