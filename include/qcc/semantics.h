#ifndef SEMANTICS_H_
#define SEMANTICS_H_

#include "qcc/unit.h"

/*
 * Resolve the declarations of a parsed translation unit and type-check its
 * expressions against the unit's target profile.
 *
 * Every binding gets a stable id assigned in declaration order, the tree is
 * annotated with the binding a node refers to and with the type of every
 * construct, and the first violation is reported as a located diagnostic.
 *
 * Returns 0 when the unit is consistent and a positive status after a
 * diagnostic has been written to stderr.
 */
int semantics_check(Unit *unit);

#endif /* SEMANTICS_H_ */
