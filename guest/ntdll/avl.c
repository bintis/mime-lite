/*
 * RTL AVL generic table and wildcard expression matching (Rtl*GenericTableAvl, RtlIsNameInExpression).
 */
#include "ntdll_private.h"

/* ------------------------------------------------------------------ RtlIsNameInExpression */

static WCHAR upcase_char(WCHAR c, PWCH table)
{
    if (table)
        return table[c];
    return RtlUpcaseUnicodeChar(c);
}

NTDLL_EXPORT BOOLEAN NTAPI RtlIsNameInExpression(PCUNICODE_STRING expression, PCUNICODE_STRING name,
                                                 BOOLEAN ignore_case, PWCH upcase_table)
{
    if (!expression || !name)
        return FALSE;
    const WCHAR *pat = expression->Buffer;
    const WCHAR *str = name->Buffer;
    ULONG plen = expression->Length / sizeof(WCHAR);
    ULONG nlen = name->Length / sizeof(WCHAR);
    if (!plen)
        return nlen == 0;
    if (plen == 1 && pat[0] == L'*')
        return TRUE;
    ULONG p = 0, n = 0, star_p = (ULONG)-1, star_n = 0;
    while (n < nlen) {
        if (p < plen) {
            WCHAR c = pat[p];
            if (c == L'*' || c == L'<') {
                star_p = p++;
                star_n = n;
                continue;
            }
            WCHAR sc = ignore_case ? upcase_char(str[n], upcase_table) : str[n];
            WCHAR pc = ignore_case ? upcase_char(c, upcase_table) : c;
            if (c == L'?' || c == L'>' || (c == L'"' && str[n] == L'.') || pc == sc) {
                p++;
                n++;
                continue;
            }
        }
        if (star_p != (ULONG)-1) {
            p = star_p + 1;
            n = ++star_n;
            continue;
        }
        return FALSE;
    }
    while (p < plen && (pat[p] == L'*' || pat[p] == L'<' || pat[p] == L'>' || pat[p] == L'"' ||
                        (pat[p] == L'.' && p + 1 < plen && (pat[p + 1] == L'*' || pat[p + 1] == L'<'))))
        p++;
    return p == plen;
}

/* ------------------------------------------------------------------ RTL_AVL_TABLE */

typedef struct _RTL_BALANCED_LINKS {
    struct _RTL_BALANCED_LINKS *Parent;
    struct _RTL_BALANCED_LINKS *LeftChild;
    struct _RTL_BALANCED_LINKS *RightChild;
    CHAR Balance;
    UCHAR Reserved[3];
} RTL_BALANCED_LINKS, *PRTL_BALANCED_LINKS;

typedef enum _RTL_GENERIC_COMPARE_RESULTS {
    GenericLessThan = 0,
    GenericGreaterThan = 1,
    GenericEqual = 2,
} RTL_GENERIC_COMPARE_RESULTS;

typedef enum _TABLE_SEARCH_RESULT {
    TableEmptyTree = 0,
    TableFoundNode = 1,
    TableInsertAsLeft = 2,
    TableInsertAsRight = 3,
} TABLE_SEARCH_RESULT, *PTABLE_SEARCH_RESULT;

typedef struct _RTL_AVL_TABLE RTL_AVL_TABLE, *PRTL_AVL_TABLE;
typedef RTL_GENERIC_COMPARE_RESULTS(NTAPI *PRTL_AVL_COMPARE_ROUTINE)(PRTL_AVL_TABLE, PVOID, PVOID);
typedef PVOID(NTAPI *PRTL_AVL_ALLOCATE_ROUTINE)(PRTL_AVL_TABLE, ULONG);
typedef void(NTAPI *PRTL_AVL_FREE_ROUTINE)(PRTL_AVL_TABLE, PVOID);

struct _RTL_AVL_TABLE {
    RTL_BALANCED_LINKS BalancedRoot;
    PVOID OrderedPointer;
    ULONG WhichOrderedElement;
    ULONG NumberGenericTableElements;
    ULONG DepthOfTree;
    PRTL_BALANCED_LINKS RestartKey;
    ULONG DeleteCount;
    PRTL_AVL_COMPARE_ROUTINE CompareRoutine;
    PRTL_AVL_ALLOCATE_ROUTINE AllocateRoutine;
    PRTL_AVL_FREE_ROUTINE FreeRoutine;
    PVOID TableContext;
};

FORCEINLINE PVOID node_data(PRTL_BALANCED_LINKS node)
{
    return node ? (PVOID)(node + 1) : nullptr;
}

FORCEINLINE BOOL is_root_sentinel(PRTL_AVL_TABLE table, PRTL_BALANCED_LINKS node)
{
    return node == &table->BalancedRoot;
}

static PRTL_BALANCED_LINKS leftmost(PRTL_BALANCED_LINKS node)
{
    if (!node)
        return nullptr;
    while (node->LeftChild)
        node = node->LeftChild;
    return node;
}

static PRTL_BALANCED_LINKS real_successor(PRTL_AVL_TABLE table, PRTL_BALANCED_LINKS node)
{
    if (!node || is_root_sentinel(table, node))
        return nullptr;
    if (node->RightChild)
        return leftmost(node->RightChild);
    PRTL_BALANCED_LINKS p = node->Parent;
    while (!is_root_sentinel(table, p) && p->RightChild == node) {
        node = p;
        p = p->Parent;
    }
    return is_root_sentinel(table, p) ? nullptr : p;
}

static PRTL_BALANCED_LINKS real_predecessor(PRTL_AVL_TABLE table, PRTL_BALANCED_LINKS node)
{
    if (!node || is_root_sentinel(table, node))
        return nullptr;
    if (node->LeftChild) {
        node = node->LeftChild;
        while (node->RightChild)
            node = node->RightChild;
        return node;
    }
    PRTL_BALANCED_LINKS p = node->Parent;
    while (!is_root_sentinel(table, p) && p->LeftChild == node) {
        node = p;
        p = p->Parent;
    }
    return is_root_sentinel(table, p) ? nullptr : p;
}

static void rotate_left(PRTL_BALANCED_LINKS x)
{
    PRTL_BALANCED_LINKS y = x->RightChild;
    x->RightChild = y->LeftChild;
    if (y->LeftChild)
        y->LeftChild->Parent = x;
    y->Parent = x->Parent;
    if (x->Parent->LeftChild == x)
        x->Parent->LeftChild = y;
    else
        x->Parent->RightChild = y;
    y->LeftChild = x;
    x->Parent = y;
}

static void rotate_right(PRTL_BALANCED_LINKS x)
{
    PRTL_BALANCED_LINKS y = x->LeftChild;
    x->LeftChild = y->RightChild;
    if (y->RightChild)
        y->RightChild->Parent = x;
    y->Parent = x->Parent;
    if (x->Parent->LeftChild == x)
        x->Parent->LeftChild = y;
    else
        x->Parent->RightChild = y;
    y->RightChild = x;
    x->Parent = y;
}

/* Rebalances a node whose balance has reached +2 or -2. Returns TRUE if the subtree height decreased by 1. */
static BOOL rebalance_node(PRTL_BALANCED_LINKS x)
{
    if (x->Balance == 2) {
        PRTL_BALANCED_LINKS r = x->RightChild;
        if (r->Balance >= 0) {
            BOOL same_height = (r->Balance == 0);
            rotate_left(x);
            if (same_height) {
                x->Balance = 1;
                r->Balance = -1;
                return FALSE;
            }
            x->Balance = 0;
            r->Balance = 0;
            return TRUE;
        } else {
            PRTL_BALANCED_LINKS rl = r->LeftChild;
            CHAR b = rl->Balance;
            rotate_right(r);
            rotate_left(x);
            x->Balance = (b == 1) ? -1 : 0;
            r->Balance = (b == -1) ? 1 : 0;
            rl->Balance = 0;
            return TRUE;
        }
    } else if (x->Balance == -2) {
        PRTL_BALANCED_LINKS l = x->LeftChild;
        if (l->Balance <= 0) {
            BOOL same_height = (l->Balance == 0);
            rotate_right(x);
            if (same_height) {
                x->Balance = -1;
                l->Balance = 1;
                return FALSE;
            }
            x->Balance = 0;
            l->Balance = 0;
            return TRUE;
        } else {
            PRTL_BALANCED_LINKS lr = l->RightChild;
            CHAR b = lr->Balance;
            rotate_left(l);
            rotate_right(x);
            x->Balance = (b == -1) ? 1 : 0;
            l->Balance = (b == 1) ? -1 : 0;
            lr->Balance = 0;
            return TRUE;
        }
    }
    return FALSE;
}

static TABLE_SEARCH_RESULT find_node_or_parent(PRTL_AVL_TABLE table, PVOID buffer, PRTL_BALANCED_LINKS *out_node)
{
    PRTL_BALANCED_LINKS cur = table->BalancedRoot.RightChild;
    if (!cur) {
        *out_node = &table->BalancedRoot;
        return TableEmptyTree;
    }
    for (;;) {
        RTL_GENERIC_COMPARE_RESULTS cmp = table->CompareRoutine(table, buffer, node_data(cur));
        if (cmp == GenericLessThan) {
            if (cur->LeftChild) {
                cur = cur->LeftChild;
            } else {
                *out_node = cur;
                return TableInsertAsLeft;
            }
        } else if (cmp == GenericGreaterThan) {
            if (cur->RightChild) {
                cur = cur->RightChild;
            } else {
                *out_node = cur;
                return TableInsertAsRight;
            }
        } else {
            *out_node = cur;
            return TableFoundNode;
        }
    }
}

NTDLL_EXPORT void NTAPI RtlInitializeGenericTableAvl(PRTL_AVL_TABLE table, PRTL_AVL_COMPARE_ROUTINE compare,
                                                     PRTL_AVL_ALLOCATE_ROUTINE allocate, PRTL_AVL_FREE_ROUTINE free_fn,
                                                     PVOID context)
{
    memset(table, 0, sizeof(*table));
    table->BalancedRoot.Parent = &table->BalancedRoot;
    table->CompareRoutine = compare;
    table->AllocateRoutine = allocate;
    table->FreeRoutine = free_fn;
    table->TableContext = context;
}

NTDLL_EXPORT PVOID NTAPI RtlInsertElementGenericTableFullAvl(PRTL_AVL_TABLE table, PVOID buffer, ULONG buffer_size,
                                                             PBOOLEAN new_element, PVOID node_or_parent,
                                                             TABLE_SEARCH_RESULT search_result)
{
    if (search_result == TableFoundNode) {
        if (new_element)
            *new_element = FALSE;
        return node_data((PRTL_BALANCED_LINKS)node_or_parent);
    }
    PRTL_BALANCED_LINKS node =
        (PRTL_BALANCED_LINKS)table->AllocateRoutine(table, (ULONG)sizeof(RTL_BALANCED_LINKS) + buffer_size);
    if (!node) {
        if (new_element)
            *new_element = FALSE;
        return nullptr;
    }
    memset(node, 0, sizeof(*node));
    if (buffer_size)
        memcpy(node_data(node), buffer, (SIZE_T)buffer_size);

    table->NumberGenericTableElements++;
    if (search_result == TableEmptyTree) {
        table->BalancedRoot.RightChild = node;
        node->Parent = &table->BalancedRoot;
        table->DepthOfTree = 1;
    } else {
        PRTL_BALANCED_LINKS parent = (PRTL_BALANCED_LINKS)node_or_parent;
        node->Parent = parent;
        if (search_result == TableInsertAsLeft)
            parent->LeftChild = node;
        else
            parent->RightChild = node;

        PRTL_BALANCED_LINKS child = node;
        PRTL_BALANCED_LINKS cur = parent;
        while (!is_root_sentinel(table, cur)) {
            if (cur->LeftChild == child)
                cur->Balance--;
            else
                cur->Balance++;
            if (cur->Balance == 0)
                break;
            if (cur->Balance == -2 || cur->Balance == 2) {
                rebalance_node(cur);
                break;
            }
            child = cur;
            cur = cur->Parent;
        }
        if (is_root_sentinel(table, cur))
            table->DepthOfTree++;
    }
    if (new_element)
        *new_element = TRUE;
    return node_data(node);
}

NTDLL_EXPORT PVOID NTAPI RtlInsertElementGenericTableAvl(PRTL_AVL_TABLE table, PVOID buffer, ULONG buffer_size,
                                                         PBOOLEAN new_element)
{
    PRTL_BALANCED_LINKS node_or_parent = nullptr;
    TABLE_SEARCH_RESULT res = find_node_or_parent(table, buffer, &node_or_parent);
    return RtlInsertElementGenericTableFullAvl(table, buffer, buffer_size, new_element, node_or_parent, res);
}

NTDLL_EXPORT PVOID NTAPI RtlLookupElementGenericTableFullAvl(PRTL_AVL_TABLE table, PVOID buffer, PVOID *node_or_parent,
                                                             PTABLE_SEARCH_RESULT search_result)
{
    PRTL_BALANCED_LINKS found = nullptr;
    TABLE_SEARCH_RESULT res = find_node_or_parent(table, buffer, &found);
    if (node_or_parent)
        *node_or_parent = found;
    if (search_result)
        *search_result = res;
    return res == TableFoundNode ? node_data(found) : nullptr;
}

NTDLL_EXPORT PVOID NTAPI RtlLookupElementGenericTableAvl(PRTL_AVL_TABLE table, PVOID buffer)
{
    PRTL_BALANCED_LINKS found = nullptr;
    TABLE_SEARCH_RESULT res = find_node_or_parent(table, buffer, &found);
    return res == TableFoundNode ? node_data(found) : nullptr;
}

NTDLL_EXPORT BOOLEAN NTAPI RtlDeleteElementGenericTableAvl(PRTL_AVL_TABLE table, PVOID buffer)
{
    PRTL_BALANCED_LINKS node = nullptr;
    if (find_node_or_parent(table, buffer, &node) != TableFoundNode)
        return FALSE;

    if (node == table->RestartKey)
        table->RestartKey = real_predecessor(table, node);
    if (node == table->OrderedPointer) {
        table->OrderedPointer = nullptr;
        table->WhichOrderedElement = 0;
    }
    table->DeleteCount++;

    /* If node has two children, swap its position with its in-order successor (which has no left child). */
    if (node->LeftChild && node->RightChild) {
        PRTL_BALANCED_LINKS succ = leftmost(node->RightChild);
        PRTL_BALANCED_LINKS n_parent = node->Parent;
        PRTL_BALANCED_LINKS n_left = node->LeftChild;
        PRTL_BALANCED_LINKS n_right = node->RightChild;
        CHAR n_bal = node->Balance;
        PRTL_BALANCED_LINKS s_parent = succ->Parent;
        PRTL_BALANCED_LINKS s_right = succ->RightChild;

        if (n_parent->LeftChild == node)
            n_parent->LeftChild = succ;
        else
            n_parent->RightChild = succ;
        succ->Parent = n_parent;
        succ->LeftChild = n_left;
        n_left->Parent = succ;
        succ->Balance = n_bal;

        if (s_parent == node) {
            succ->RightChild = node;
            node->Parent = succ;
        } else {
            succ->RightChild = n_right;
            n_right->Parent = succ;
            s_parent->LeftChild = node;
            node->Parent = s_parent;
        }
        node->LeftChild = nullptr;
        node->RightChild = s_right;
        if (s_right)
            s_right->Parent = node;
    }

    PRTL_BALANCED_LINKS child = node->LeftChild ? node->LeftChild : node->RightChild;
    PRTL_BALANCED_LINKS parent = node->Parent;
    BOOL was_left = (parent->LeftChild == node);
    if (was_left)
        parent->LeftChild = child;
    else
        parent->RightChild = child;
    if (child)
        child->Parent = parent;

    PRTL_BALANCED_LINKS cur = parent;
    while (!is_root_sentinel(table, cur)) {
        if (was_left)
            cur->Balance++;
        else
            cur->Balance--;
        if (cur->Balance == 1 || cur->Balance == -1)
            break;
        PRTL_BALANCED_LINKS next_parent = cur->Parent;
        BOOL next_was_left = !is_root_sentinel(table, next_parent) && (next_parent->LeftChild == cur);
        if (cur->Balance == 2 || cur->Balance == -2) {
            if (!rebalance_node(cur))
                break;
        }
        cur = next_parent;
        was_left = next_was_left;
    }
    if (is_root_sentinel(table, cur) && table->DepthOfTree > 0)
        table->DepthOfTree--;

    table->NumberGenericTableElements--;
    table->FreeRoutine(table, node);
    return TRUE;
}

NTDLL_EXPORT PVOID NTAPI RtlEnumerateGenericTableAvl(PRTL_AVL_TABLE table, BOOLEAN restart)
{
    if (restart)
        table->RestartKey = leftmost(table->BalancedRoot.RightChild);
    else if (table->RestartKey)
        table->RestartKey = real_successor(table, table->RestartKey);
    return node_data(table->RestartKey);
}

NTDLL_EXPORT PVOID NTAPI RtlEnumerateGenericTableWithoutSplayingAvl(PRTL_AVL_TABLE table, PVOID *restart_key)
{
    if (!restart_key)
        return nullptr;
    PRTL_BALANCED_LINKS cur = (PRTL_BALANCED_LINKS)*restart_key;
    if (!cur)
        cur = leftmost(table->BalancedRoot.RightChild);
    else
        cur = real_successor(table, cur);
    *restart_key = cur;
    return node_data(cur);
}

NTDLL_EXPORT BOOLEAN NTAPI RtlIsGenericTableEmptyAvl(PRTL_AVL_TABLE table)
{
    return table->NumberGenericTableElements == 0;
}

NTDLL_EXPORT ULONG NTAPI RtlNumberGenericTableElementsAvl(PRTL_AVL_TABLE table)
{
    return table->NumberGenericTableElements;
}

NTDLL_EXPORT PVOID NTAPI RtlGetElementGenericTableAvl(PRTL_AVL_TABLE table, ULONG index)
{
    if (index >= table->NumberGenericTableElements)
        return nullptr;
    PRTL_BALANCED_LINKS cur = leftmost(table->BalancedRoot.RightChild);
    for (ULONG i = 0; i < index && cur; i++)
        cur = real_successor(table, cur);
    return node_data(cur);
}
