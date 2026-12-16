#ifndef TYPE_H_
#define TYPE_H_

#include <stdbool.h>

#include "qcc/list.h"
#include "qcc/token.h"

/* Type category masks for efficient type checking */
#define TYPE_CAT_ARITHMETIC (0x00FF)  /* All numeric types */
#define TYPE_CAT_INTEGER   (0x001F)   /* All integer types */
#define TYPE_CAT_FLOATING  (0x00E0)   /* All floating point types */
#define TYPE_CAT_AGGREGATE (0x0600)   /* struct/union types */
#define TYPE_CAT_DERIVED   (0x3800)   /* pointer/array/function types */

/* Helper macros for type checking */
#define TYPE_IS_ARITHMETIC(t) ((t)->kind & TYPE_CAT_ARITHMETIC)
#define TYPE_IS_INTEGER(t)    (((t)->kind & (TYPE_CAT_INTEGER | TYPE_ENUM | TYPE_BOOL)) != 0)
#define TYPE_IS_FLOATING(t)   ((t)->kind & TYPE_CAT_FLOATING)
#define TYPE_IS_AGGREGATE(t)  ((t)->kind & TYPE_CAT_AGGREGATE)
#define TYPE_IS_DERIVED(t)    ((t)->kind & TYPE_CAT_DERIVED)

/* qcc/target.h, forward declared to keep the target header out of every
   translation unit that only needs a Type */
struct target;

typedef struct type Type;
extern Type* pred_enum;
extern Type* pred_void;
extern Type* pred_bool;
extern Type* pred_char;
extern Type* pred_short;
extern Type* pred_int;
extern Type* pred_long;
extern Type* pred_llong;
extern Type* pred_uchar;
extern Type* pred_ushort;
extern Type* pred_uint;
extern Type* pred_ulong;
extern Type* pred_va_list;
extern Type* pred_ullong;
extern Type* pred_float;
extern Type* pred_double;
extern Type* pred_ldouble;

typedef struct field Field;
struct field {
  Type* type;
  const Token* name;
  int index;
  int align;
  int offset;
  struct {
    int offset;
    int length;
  } bitfield;
  Field* next;
};

struct type {
  enum {
    TYPE_CHAR     = 1,
    TYPE_SHORT    = 1 << 2,
    TYPE_INTEGER  = 1 << 3,
    TYPE_LONG     = 1 << 4,
    /* the spare bit inside the TYPE_CAT_INTEGER mask, so the category
       tests cover long long without renumbering the other kinds */
    TYPE_LLONG    = 1 << 1,
    TYPE_FLOAT    = 1 << 5,
    TYPE_DOUBLE   = 1 << 6,
    TYPE_LDOUBLE  = 1 << 7,
    TYPE_ARRAY    = 1 << 8,
    TYPE_STRUCT   = 1 << 9,
    TYPE_UNION    = 1 << 10,
    TYPE_ENUM     = 1 << 11,
    TYPE_POINTER  = 1 << 12,
    TYPE_FUNCTION = 1 << 13,
    TYPE_VOID     = 1 << 14,
    TYPE_BOOL     = 1 << 15
  } kind;
  int size;
  int align;
  bool sign;
  /* predefined singleton type; owned statically and never freed */
  bool builtin;
  /* already recorded in the owning unit's owned_types list */
  bool owned;
  union {
    struct {
      Type* atype;
      int length;
    } ty_array;

    // function type
    struct {
      /* procedure attributes */
      bool is_inline;
      bool is_local;
      bool is_variadic;
      /* whether the declarator carried a parameter-type list: "f()" is an
         old-style declaration without a prototype, "f(void)" and any
         named-parameter list are prototypes (6.2.1/6.5.4.7) */
      bool has_prototype;
      /* stack size calculated after parsing params/locals */
      int stacksz;
      List* params;
      List* locals;
      /* list of ast nodes of labels in local procedure */
      List* labels;
      /* return type of function */
      Type* rtype;
    } ty_func;

    // struct/union types
    struct {
      bool is_packed;
      bool is_flexible;
      bool is_anon;
      Field* fields;
    } ty_comp;

    Type* ty_ptr;
  };

  /* Parameter types of a function type.  They live outside the union so that
     a type can be copied by value without losing them; ty_func.rtype still
     carries the return type. */
  Type** param_types;
  int param_count;
  bool is_atomic;
};

/* target binding: sizes, alignments, signedness and ranks come from the
   bound profile only, never from the host compiler */
const struct target* type_target(void);
void type_bind_target(const struct target* target);

/* spelled name of a type, e.g. "int" or "unsigned long" */
const char* type_name(const Type* type);

/* integer conversion rank of a type, 0 when it is not an integer type */
int type_rank(const Type* type);

void type_destroy(Type* type);

/* frees a type owned by a translation unit; never call it on a pred type */
void type_free(Type* type);

/* helper functions, check attributes of types */
bool type_ischar(Type* type);
bool type_isint(Type* type);
bool type_isshort(Type* type);
bool type_islong(Type* type);
bool type_isunsign(const Type* type);
bool type_isnum(Type* type);
bool type_isptr(Type* type);
bool type_isfunc(Type* type);
bool type_isvoid(Type* type);

/* reference and dereference type */
Type* type_ptrto(Type* type);
Type* type_ptrfrom(Type* type);

/* aggregate type constructors */
Type* type_array(Type* type, int length);
Type* type_struct(void);

/* function constructor: copies `count` parameter types; `has_prototype`
   distinguishes "f()" (0) from "f(void)"/parameter lists (1) */
Type* type_func(Type* rtype, Type** params, int count, int has_prototype);
Type* type_atomic(Type* type);
bool type_isatomic(const Type* type);

/* type checking functionality, check if two types are compatible*/
int type_iseq(Type* t1, Type* t2);

/* type conversion for arithmetic */
Type* type_conv(Type* t1, Type* t2);

/* debugging for types */
void type_dump(Type* type);
#endif // TYPE_H_
