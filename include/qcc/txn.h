#ifndef QCC_TXN_H_
#define QCC_TXN_H_

#include "qcc/llir.h"

/* IrTxn is opaque (PIMPL); struct definition lives in src/txn.c. */
IrTxn *ir_txn_begin(IrFunction *f);
int ir_txn_commit(IrTxn *txn);
int ir_txn_rollback(IrTxn *txn);
void ir_txn_free(IrTxn *txn);
int ir_txn_changed(const IrTxn *txn);
void ir_txn_set_changed(IrTxn *txn, int v);
IrFunction *ir_txn_function(const IrTxn *txn);

/* IrModuleTxn is opaque (PIMPL); struct definition lives in src/txn.c.
 *
 * A module transaction records the function and data ordering by handle and
 * snapshots function contents lazily, so untouched functions cost nothing.
 * Rollback restores snapshotted function contents, drops definitions created
 * inside the transaction and rebuilds the recorded ordering.
 *
 * Removal is destructive: ir_module_prune frees definitions and their handles
 * are never reissued, so a pruned node cannot be restored by a rollback. Do
 * not prune inside a transaction you may still roll back. */
typedef struct IrModuleTxn IrModuleTxn;

IrModuleTxn *ir_txn_begin_module(IrModule *m);
int ir_txn_commit_module(IrModuleTxn *txn);
int ir_txn_rollback_module(IrModuleTxn *txn);
void ir_txn_free_module(IrModuleTxn *txn);
IrModule *ir_txn_module(const IrModuleTxn *txn);
int ir_txn_module_changed(const IrModuleTxn *txn);
void ir_txn_module_set_changed(IrModuleTxn *txn, int v);
/* Lazily snapshot f and return its transaction. Returns NULL for a function
 * created after the transaction began, or on allocation failure. */
IrTxn *ir_txn_module_function(IrModuleTxn *txn, IrFunction *f);

#endif /* QCC_TXN_H_ */
