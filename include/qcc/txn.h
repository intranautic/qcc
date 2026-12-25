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

#endif /* QCC_TXN_H_ */