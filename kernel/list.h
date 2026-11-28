#ifndef LIST_H
#define LIST_H

#include <stdint.h>
#include <stddef.h>

/*
 * Intrusive doubly-linked circular list.
 *
 * Usage: embed a list_node_t inside your struct, then use the
 * container_of macro to get back to the containing struct.
 *
 * An empty list is a sentinel node whose next and prev point to itself.
 *
 * Orientation: Sentinal->next = head and tail->next = sentinal
 * Insert at tail and remove from head (FIFO)
 */

typedef struct list_node {
    struct list_node *next;
    struct list_node *prev;
} list_node_t;

/* Initialise a sentinel node (makes an empty list) */
static inline void list_init(list_node_t *sentinel)
{
    sentinel->next = sentinel;
    sentinel->prev = sentinel;
}

/* Returns 1 if the list is empty (sentinel points to itself) */
static inline int list_is_empty(const list_node_t *sentinel)
{
    return sentinel->next == sentinel;
}

/* Insert 'node' at the TAIL of the list (before sentinel).
   For round-robin: newly readied tasks go to the back of their priority queue. */
static inline void list_append(list_node_t *sentinel, list_node_t *node)
{
    node->prev = sentinel->prev;
    node->next = sentinel;
    sentinel->prev->next = node;
    sentinel->prev = node;
}

/* Insert 'node' at the HEAD of the list (after sentinel).
   Useful for re-inserting a task at front priority. */
static inline void list_prepend(list_node_t *sentinel, list_node_t *node)
{
    node->next = sentinel->next;
    node->prev = sentinel;
    sentinel->next->prev = node;
    sentinel->next = node;
}

/* Remove 'node' from whatever list it's in. O(1). */
static inline void list_remove(list_node_t *node)
{
    node->prev->next = node->next;
    node->next->prev = node->prev;
    node->next = node;  /* point to self — safe for double-remove checks */
    node->prev = node;
}

/* Return the first node in the list (the one after sentinel).
   Caller must check list_is_empty() first! */
static inline list_node_t *list_head(list_node_t *sentinel)
{
    return sentinel->next;
}

/*
 * container_of — given a pointer to a member field of a struct,
 * return a pointer to the containing struct.
 *
 * Example: given list_node_t *n that is the 'ready_node' field of tcb_t,
 *          tcb_t *t = CONTAINER_OF(n, tcb_t, ready_node);
 */
#define CONTAINER_OF(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

#endif /* LIST_H */