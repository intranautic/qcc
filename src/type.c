#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qcc/initalloc.h"
#include "qcc/target.h"
#include "qcc/type.h"

/*
 * Canonical predicate types.
 *
 * size, align and sign are NOT written here: they are filled in from the
 * bound target profile by type_bind_target(), so that the target record
 * stays the single source of every type property.
 */
Type *pred_void = &(Type){.kind = TYPE_VOID};
Type *pred_bool = &(Type){.kind = TYPE_BOOL};
Type *pred_enum = &(Type){.kind = TYPE_ENUM};

Type *pred_char = &(Type){.kind = TYPE_CHAR, .sign = true};
Type *pred_short = &(Type){.kind = TYPE_SHORT, .sign = true};
Type *pred_int = &(Type){.kind = TYPE_INTEGER, .sign = true};
Type *pred_long = &(Type){.kind = TYPE_LONG, .sign = true};
Type *pred_llong = &(Type){.kind = TYPE_LLONG, .sign = true};

Type *pred_uchar = &(Type){.kind = TYPE_CHAR};
Type *pred_ushort = &(Type){.kind = TYPE_SHORT};
Type *pred_uint = &(Type){.kind = TYPE_INTEGER};
Type *pred_ulong = &(Type){.kind = TYPE_LONG};
Type *pred_ullong = &(Type){.kind = TYPE_LLONG};

Type *pred_float = &(Type){.kind = TYPE_FLOAT};
Type *pred_double = &(Type){.kind = TYPE_DOUBLE};
Type *pred_ldouble = &(Type){.kind = TYPE_LDOUBLE};

/* va_list: array[1] of an element sized by the target profile (SysV struct
   on Linux, a single pointer cell on Windows; the QBE backend owns the
   register save area layout).  Declared as an array so ordinary
   expression/parameter rules decay it to a pointer, matching GCC's
   __builtin_va_list. */
static Type va_list_struct = {
    .kind = TYPE_STRUCT, .size = 24, .align = 8, .builtin = true};
Type *pred_va_list =
    &(Type){.kind = TYPE_ARRAY,
            .size = 24,
            .align = 8,
            .builtin = true,
            .ty_array = {.atype = &va_list_struct, .length = 1}};

/* the profile every predicate type is sized from */
static const Target *bound_target = NULL;

static void bind_pred(Type *type, TargetTypeId id) {
  const TargetTypeInfo *info = target_type_info(bound_target, id);

  if (!type || !info)
    return;

  type->size = info->size;
  type->align = info->align;
  type->sign = info->is_signed;
}

void type_bind_target(const struct target *target) {
  if (!target || bound_target == target)
    return;

  bound_target = target;

  bind_pred(pred_void, TARGET_TYPE_VOID);
  bind_pred(pred_bool, TARGET_TYPE_BOOL);
  bind_pred(pred_enum, TARGET_TYPE_ENUM);
  /* plain char takes its signedness from the target */
  bind_pred(pred_char,
            target->char_is_signed ? TARGET_TYPE_CHAR : TARGET_TYPE_UCHAR);
  bind_pred(pred_uchar, TARGET_TYPE_UCHAR);
  bind_pred(pred_short, TARGET_TYPE_SHORT);
  bind_pred(pred_ushort, TARGET_TYPE_USHORT);
  bind_pred(pred_int, TARGET_TYPE_INT);
  bind_pred(pred_uint, TARGET_TYPE_UINT);
  bind_pred(pred_long, TARGET_TYPE_LONG);
  bind_pred(pred_ulong, TARGET_TYPE_ULONG);
  bind_pred(pred_llong, TARGET_TYPE_LLONG);
  bind_pred(pred_ullong, TARGET_TYPE_ULLONG);
  bind_pred(pred_float, TARGET_TYPE_FLOAT);
  bind_pred(pred_double, TARGET_TYPE_DOUBLE);
  bind_pred(pred_ldouble, TARGET_TYPE_LDOUBLE);

  /* va_list is not a TargetTypeInfo row; its cell comes from the profile */
  va_list_struct.size = target->va_list_size;
  va_list_struct.align = target->va_list_align;
  pred_va_list->size = target->va_list_size;
  pred_va_list->align = target->va_list_align;
}

const struct target *type_target(void) {
  if (!bound_target)
    type_bind_target(target_x86_64_linux());
  return bound_target;
}

static TargetTypeId type_target_id(const Type *type) {
  if (!type)
    return TARGET_TYPE_VOID;
  if (type->kind & TYPE_VOID)
    return TARGET_TYPE_VOID;
  if (type->kind & TYPE_BOOL)
    return TARGET_TYPE_BOOL;
  if (type->kind & TYPE_CHAR)
    return type->sign ? TARGET_TYPE_CHAR : TARGET_TYPE_UCHAR;
  if (type->kind & TYPE_SHORT)
    return type->sign ? TARGET_TYPE_SHORT : TARGET_TYPE_USHORT;
  if (type->kind & TYPE_INTEGER)
    return type->sign ? TARGET_TYPE_INT : TARGET_TYPE_UINT;
  if (type->kind & TYPE_LONG)
    return type->sign ? TARGET_TYPE_LONG : TARGET_TYPE_ULONG;
  if (type->kind & TYPE_LLONG)
    return type->sign ? TARGET_TYPE_LLONG : TARGET_TYPE_ULLONG;
  if (type->kind & TYPE_FLOAT)
    return TARGET_TYPE_FLOAT;
  if (type->kind & TYPE_DOUBLE)
    return TARGET_TYPE_DOUBLE;
  if (type->kind & TYPE_LDOUBLE)
    return TARGET_TYPE_LDOUBLE;
  if (type->kind & TYPE_POINTER)
    return TARGET_TYPE_POINTER;
  if (type->kind & TYPE_ENUM)
    return TARGET_TYPE_ENUM;
  return TARGET_TYPE_VOID;
}

const char *type_name(const Type *type) {
  if (!type)
    return "<none>";
  if (type->kind & TYPE_VOID)
    return "void";
  if (type->kind & TYPE_BOOL)
    return "_Bool";
  if (type->kind & TYPE_CHAR)
    return type->sign ? "char" : "unsigned char";
  if (type->kind & TYPE_SHORT)
    return type->sign ? "short" : "unsigned short";
  if (type->kind & TYPE_INTEGER)
    return type->sign ? "int" : "unsigned int";
  if (type->kind & TYPE_LONG)
    return type->sign ? "long" : "unsigned long";
  if (type->kind & TYPE_LLONG)
    return type->sign ? "long long" : "unsigned long long";
  if (type->kind & TYPE_FLOAT)
    return "float";
  if (type->kind & TYPE_DOUBLE)
    return "double";
  if (type->kind & TYPE_LDOUBLE)
    return "long double";
  if (type->kind & TYPE_ENUM)
    return "enum";
  if (type->kind & TYPE_POINTER)
    return "pointer";
  if (type->kind & TYPE_ARRAY)
    return "array";
  if (type->kind & TYPE_FUNCTION)
    return "function";
  if (type->kind & TYPE_STRUCT)
    return "struct";
  if (type->kind & TYPE_UNION)
    return "union";
  return "<type>";
}

int type_rank(const Type *type) {
  const TargetTypeInfo *info =
      target_type_info(type_target(), type_target_id(type));
  return info ? info->rank : 0;
}

/* --- public type api --- */
void type_destroy(Type *type) { (void)type; }

void type_free(Type *type) {
  if (!type)
    return;
  if (type->kind & (TYPE_STRUCT | TYPE_UNION)) {
    Field *f = type->ty_comp.fields;
    while (f) {
      Field *next = f->next;
      free(f);
      f = next;
    }
  }
  free(type->param_types);
  free(type);
}

bool type_ischar(Type *type) { return type->kind & TYPE_CHAR; }
bool type_isshort(Type *type) { return type->kind & TYPE_SHORT; }
bool type_isint(Type *type) { return type->kind & TYPE_INTEGER; }
bool type_islong(Type *type) { return type->kind & TYPE_LONG; }
bool type_isunsign(const Type *type) { return !type->sign; }
bool type_isnum(Type *type) {
  return type && (type_ischar(type) || type_isshort(type) || type_isint(type) ||
                  type_islong(type) || (type->kind & TYPE_LLONG));
}

bool type_isptr(Type *type) { return type && (type->kind & TYPE_POINTER); }
bool type_isfunc(Type *type) { return type && (type->kind & TYPE_FUNCTION); }
bool type_isvoid(Type *type) { return type && (type->kind & TYPE_VOID); }

Type *type_ptrto(Type *type) {
  const TargetTypeInfo *info =
      target_type_info(type_target(), TARGET_TYPE_POINTER);

  return (type) ? INIT_ALLOC(Type, {.kind = TYPE_POINTER,
                                    .size = info ? info->size : 0,
                                    .align = info ? info->align : 0,
                                    .ty_ptr = type})
                : NULL;
}

Type *type_ptrfrom(Type *type) {
  return (type_isptr(type)) ? type->ty_ptr : NULL;
}

Type *type_atomic(Type *type) {
  Type *copy;
  if (!type || type->is_atomic)
    return type;
  if (type->kind & (TYPE_STRUCT | TYPE_UNION | TYPE_ARRAY | TYPE_FUNCTION))
    return type;
  copy = (Type *)malloc(sizeof *copy);
  if (!copy)
    return NULL;
  *copy = *type;
  copy->is_atomic = true;
  copy->builtin = false;
  copy->owned = false;
  return copy;
}

bool type_isatomic(const Type *type) { return type && type->is_atomic; }

Type *type_array(Type *type, int length) {
  return (type) ? INIT_ALLOC(Type, {.kind = TYPE_ARRAY,
                                    .size = type->size * length,
                                    .align = type->align,
                                    .ty_array.atype = type,
                                    .ty_array.length = length})
                : NULL;
}

Type *type_struct(void) {
  Type *type = (Type *)calloc(1, sizeof(Type));

  if (type)
    type->kind = TYPE_STRUCT;
  return type;
}

Type *type_func(Type *rtype, Type **params, int count, int has_prototype) {
  Type *type;

  if (!rtype || count < 0)
    return NULL;

  type = (Type *)calloc(1, sizeof(Type));
  if (!type)
    return NULL;

  type->kind = TYPE_FUNCTION;
  type->ty_func.rtype = rtype;
  type->ty_func.has_prototype = has_prototype ? true : false;
  type->param_count = count;

  if (count > 0 && params) {
    type->param_types = (Type **)calloc((size_t)count, sizeof(Type *));
    if (!type->param_types) {
      free(type);
      return NULL;
    }
    memcpy(type->param_types, params, (size_t)count * sizeof(Type *));
  }

  /* a function type is not an object type: size and align stay zero */
  return type;
}

int type_iseq(Type *t1, Type *t2) {
  int i;

  if (t1 == t2)
    return 1;
  if (!t1 || !t2)
    return 0;
  if (t1->kind != t2->kind)
    return 0;
  if (t1->sign != t2->sign)
    return 0;

  if (t1->kind & TYPE_FUNCTION) {
    if (!type_iseq(t1->ty_func.rtype, t2->ty_func.rtype))
      return 0;
    /* a prototype declaration is not the same type as an old-style "()"
       declaration; compatibility across the difference is a checker-level
       composite rule, not silent type identity */
    if (t1->ty_func.has_prototype != t2->ty_func.has_prototype)
      return 0;
    if (t1->param_count != t2->param_count)
      return 0;
    for (i = 0; i < t1->param_count; i++) {
      if (!type_iseq(t1->param_types[i], t2->param_types[i]))
        return 0;
    }
    return 1;
  }

  if (t1->kind & TYPE_POINTER)
    return type_iseq(t1->ty_ptr, t2->ty_ptr);

  if (t1->kind & TYPE_ARRAY)
    return t1->ty_array.length == t2->ty_array.length &&
           type_iseq(t1->ty_array.atype, t2->ty_array.atype);

  return 1;
}

static Type *type_unsigned_of(Type *type) {
  if (type == pred_char)
    return pred_uchar;
  if (type == pred_short)
    return pred_ushort;
  if (type == pred_int)
    return pred_uint;
  if (type == pred_long)
    return pred_ulong;
  if (type == pred_llong)
    return pred_ullong;
  return type;
}

/*
 * Usual arithmetic conversions (6.3.1.8).  Ranks come from the target, so a
 * type that is wider on some other profile does not silently win here.
 */
Type *type_conv(Type *t1, Type *t2) {
  Type *s;
  Type *u;

  if (!t1 || !t2)
    return t1 ? t1 : t2;
  if (type_iseq(t1, t2))
    return t1;
  if (!(TYPE_IS_ARITHMETIC(t1) && TYPE_IS_ARITHMETIC(t2)))
    return t1;

  if (TYPE_IS_FLOATING(t1) || TYPE_IS_FLOATING(t2)) {
    if (TYPE_IS_FLOATING(t1) && TYPE_IS_FLOATING(t2))
      return t1->size >= t2->size ? t1 : t2;
    return TYPE_IS_FLOATING(t1) ? t1 : t2;
  }

  if (t1->sign == t2->sign)
    return type_rank(t1) >= type_rank(t2) ? t1 : t2;

  s = t1->sign ? t1 : t2;
  u = t1->sign ? t2 : t1;

  if (type_rank(u) >= type_rank(s))
    return u;
  /* the signed type can represent every value of the unsigned one */
  if (s->size > u->size)
    return s;
  return type_unsigned_of(s);
}

static const char *kind_tostr(int kind) {
  if (kind & TYPE_CHAR)
    return "TYPE_CHAR";
  if (kind & TYPE_SHORT)
    return "TYPE_SHORT";
  if (kind & TYPE_INTEGER)
    return "TYPE_INTEGER";
  if (kind & TYPE_LONG)
    return "TYPE_LONG";
  if (kind & TYPE_LLONG)
    return "TYPE_LLONG";
  if (kind & TYPE_FLOAT)
    return "TYPE_FLOAT";
  if (kind & TYPE_DOUBLE)
    return "TYPE_DOUBLE";
  if (kind & TYPE_LDOUBLE)
    return "TYPE_LDOUBLE";
  if (kind & TYPE_ARRAY)
    return "TYPE_ARRAY";
  if (kind & TYPE_STRUCT)
    return "TYPE_STRUCT";
  if (kind & TYPE_UNION)
    return "TYPE_UNION";
  if (kind & TYPE_ENUM)
    return "TYPE_ENUM";
  if (kind & TYPE_POINTER)
    return "TYPE_POINTER";
  if (kind & TYPE_FUNCTION)
    return "TYPE_FUNCTION";
  if (kind & TYPE_VOID)
    return "TYPE_VOID";
  if (kind & TYPE_BOOL)
    return "TYPE_BOOL";
  return "TYPE_ERROR";
}

void type_dump(Type *type) {
  if (!type)
    return;

  printf("Type {\n\tkind: %s\n\tsize: %d\n\talign: %d\n\tsign: %d\n}\n",
         kind_tostr(type->kind), type->size, type->align, type->sign);
  return;
}
