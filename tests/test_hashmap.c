#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include "qcc/hashmap.h"

#define TEST_STRLEN   32

static const char* test_cases[HASHMAP_DEFAULT] = {
  "PnAsOD0JdtBROoi5",
  "4bGbR2rNzxG1ZsSz",
  "z8ETfHgLnfZCLjOT",
  "hR6uHeYZkMK3e4JQ",
  "X57IEgAqD56PuQ19",
  "bTVg1RxwXq6nLFPw",
  "d5Qf9KqP5KsEcLuq",
  "16iJM4AtwFXjNpJk",
  "8QSMI97nae9PxByg",
  "6NA3kToxGMaab7Vn",
  "nQdtvZMLDgAqDEcl",
  "2BOaRnX78gBx23OZ",
  "flvxGkMFJN5NBeCt",
  "FdClUZ6ZV7fQf6h9",
  "TqWMrThaHthoVbUA",
  "hYPR5pSGxIPmPJDy",
  "q3r8Wm2ZcV7xN1kP",
  "L9sT4bY6hJ0dF5gA",
  "wE1uI8oR2pM7nC3v",
  "K6zX0aQ4jS9fB2mD",
  "c7VpL3tH8yW1qN5r",
  "G2hF9sK4xJ6vR0bM",
  "m5NcD8qW3pT7zL1u",
  "A0yE6kU9rB4gH2jS",
  "Z8vI1pM6nX3tC9wQ",
  "d4JfR7bK2sY5aL0e",
  "P9xT2gN8hW6mV1qC",
  "u3MqH5cD0zF7rB8k",
  "S6nY4wL9tJ2pX0aV",
  "e1KvB8sP5mR3hG7d",
  "C0tU7jF2qW9nZ4xH"
};

int main(void) {
  /* Deterministic, distinct keys keep the test independent of random bytes. */
  char keys[HASHMAP_DEFAULT][TEST_STRLEN + 1] = {0};
  for (int i = 0; i < HASHMAP_DEFAULT; ++i)
    snprintf(keys[i], sizeof keys[i], "%s", test_cases[i]);

  Hashmap* hashmap = hashmap_create();
  assert(hashmap != NULL);

  // test hashmap_insert insert
  for (size_t i = 0; i < HASHMAP_DEFAULT; ++i) {
    assert(
      hashmap_insert(hashmap, & (Entry) {
        .key = keys[i],
        .value = (void *)i
      }) != -1
    );
  }
  assert(hashmap->in_use == HASHMAP_DEFAULT);
  assert(hashmap->capacity == HASHMAP_DEFAULT);

  // test hashmap_retrieve
  for (size_t i = 0; i < HASHMAP_DEFAULT; ++i)
    assert((size_t) hashmap_retrieve(hashmap, keys[i])->value == i);

  // test enumerate
  List* entry_list = hashmap_enumerate(hashmap);
  assert((size_t) list_length(entry_list) == HASHMAP_DEFAULT);
  list_destroy(entry_list);

  // test remove
  for (size_t i = 0; i < HASHMAP_DEFAULT; ++i)
    assert(hashmap_remove(hashmap, keys[i]) != -1);

  // test grow and operation on resized hashmap
  // hashmap should dynamically scale implicitly
  // destroy before to prevent potential collisions
  assert(
    hashmap_insert(hashmap, &(Entry){
      .key = "abcd",
      .value = NULL
    }) != -1
  );

  assert(hashmap->capacity == HASHMAP_DEFAULT<<1);
  // tombstones should be evicted during hashmap growth operation
  assert(hashmap->in_use == 1);
  // should be no memory leaks or santitization errors
  hashmap_destroy(hashmap);

  // lookup must match the whole key, not a prefix of a stored key
  hashmap = hashmap_create();
  assert(hashmap != NULL);
  assert(hashmap_insert(hashmap, &(Entry){
    .key = "alpha",
    .value = (void *)1
  }) != -1);
  assert(hashmap_retrieve(hashmap, "al") == NULL);
  assert(hashmap_retrieve(hashmap, "alph") == NULL);
  assert(hashmap_retrieve(hashmap, "alpha") != NULL);
  assert(hashmap_nretrieve(hashmap, "alphabet", 5)->value == (void *)1);
  hashmap_destroy(hashmap);
  return 0;
}
