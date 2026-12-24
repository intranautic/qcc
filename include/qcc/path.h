#ifndef PATH_H_
#define PATH_H_

/*
 * Join a directory and a file name into an owned path.  An empty directory
 * yields a copy of `name`.  Returns NULL on allocation failure or bad input.
 */
char *path_join(const char *dir, const char *name);

#endif /* PATH_H_ */
