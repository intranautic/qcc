/* qcc/opaque.h — Higher-order macros for opaque (PIMPL) types.
 *
 * These macros generate getter/setter boilerplate for opaque types, eliminating
 * the repetitive hand-writing of each accessor.  The pattern:
 *
 *   1. Declare the opaque type in the public header:
 *        typedef struct Foo Foo;
 *
 *   2. Declare accessors (in .h) with OPAQUE_FIELD* macros:
 *        OPAQUE_FIELD(Foo, foo, int, bar);          // getter + setter
 *        OPAQUE_FIELD_RO(Foo, foo, int, count);     // getter only
 *        OPAQUE_FIELD_PTR(Foo, foo, int *, items);  // pointer-to-internal
 *        OPAQUE_FIELD_STR(Foo, foo, name);           // const char* getter
 *
 *   3. Define the struct (in .c):
 *        struct Foo { int bar; int count; int *items; const char *name; };
 *
 *   4. Implement accessors (in .c) with the corresponding *_IMPL macros:
 *        OPAQUE_FIELD_IMPL(Foo, foo, int, bar);
 *        OPAQUE_FIELD_RO_IMPL(Foo, foo, int, count);
 *        OPAQUE_FIELD_PTR_IMPL(Foo, foo, int *, items);
 *        OPAQUE_FIELD_STR_IMPL(Foo, foo, name);
 *
 * Each macro expands to a single function definition/declaration, so they can
 * be used inside or outside function bodies, in headers or implementation files.
 *
 * The macros are "higher-order" in the sense that they take a field descriptor
 * (type + name) and produce code — the caller lists fields once and the macro
 * generates the corresponding accessor boilerplate.
 */

#ifndef QCC_OPAQUE_H_
#define QCC_OPAQUE_H_

/* ------------------------------------------------------------------ */
/* Declaration macros (use in public headers)                          */
/* ------------------------------------------------------------------ */

/* Value field: generates getter returning obj->field (or 0/NULL) plus setter. */
#define OPAQUE_FIELD(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(const Type *obj); \
    void Prefix##_set_##FieldName(Type *obj, FieldType v)

/* Read-only value field: getter only. */
#define OPAQUE_FIELD_RO(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(const Type *obj)

/* Pointer-to-internal-field: getter returns &obj->field (mutable), no setter. */
#define OPAQUE_FIELD_PTR(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(Type *obj)

/* String field: getter returns const char* (NULL-safe, no cast). */
#define OPAQUE_FIELD_STR(Type, Prefix, FieldName) \
    const char *Prefix##_##FieldName(const Type *obj)

/* ------------------------------------------------------------------ */
/* Definition macros (use in .c implementation files)                  */
/* ------------------------------------------------------------------ */

#define OPAQUE_FIELD_IMPL(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(const Type *obj) { \
        return obj ? obj->FieldName : (FieldType)0; \
    } \
    void Prefix##_set_##FieldName(Type *obj, FieldType v) { \
        if (obj) obj->FieldName = v; \
    }

#define OPAQUE_FIELD_RO_IMPL(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(const Type *obj) { \
        return obj ? obj->FieldName : (FieldType)0; \
    }

#define OPAQUE_FIELD_PTR_IMPL(Type, Prefix, FieldType, FieldName) \
    FieldType Prefix##_##FieldName(Type *obj) { \
        return obj ? &obj->FieldName : NULL; \
    }

#define OPAQUE_FIELD_STR_IMPL(Type, Prefix, FieldName) \
    const char *Prefix##_##FieldName(const Type *obj) { \
        return obj ? obj->FieldName : NULL; \
    }

/* ------------------------------------------------------------------ */
/* Convenience: opaque type declaration (incomplete type in header)    */
/* ------------------------------------------------------------------ */

#define OPAQUE_TYPE(Type) typedef struct Type Type;

#endif /* QCC_OPAQUE_H_ */
