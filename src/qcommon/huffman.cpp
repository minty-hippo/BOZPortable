#include "huffman.h"
#include <universal/com_shared.h>
#include <cstdlib>
#include <universal/q_shared.h>

thread_local int bloc;

int __cdecl get_bit(const unsigned __int8 *fin)
{
    int t; // [esp+0h] [ebp-4h]

    t = ((int)fin[bloc >> 3] >> (bloc & 7)) & 1; 
    bloc = bloc + 1;
    return t;
}

void __cdecl Huff_offsetReceive(nodetype *node, int *ch, const unsigned __int8 *fin, int *offset)
{
    bloc = *offset;
    while (node && node->symbol == 257)
    {
        if (get_bit(fin))
            node = node->right;
        else
            node = node->left;
    }
    if (node)
    {
        *ch = node->symbol;
        *offset = bloc;
    }
    else
    {
        *ch = 0;
    }
}

void __cdecl huffman_send(nodetype *node, nodetype *child, unsigned __int8 *fout)
{
    if ( node->parent )
        huffman_send(node->parent, node, fout);
    if ( child )
    {
        if ( node->right == child )
            add_bit(1, fout);
        else
            add_bit(0, fout);
    }
}

void __cdecl add_bit(char bit, unsigned __int8 *fout)
{
    if ((bloc & 7) == 0)
        fout[bloc >> 3] = 0;
    fout[bloc >> 3] = (bit << (bloc & 7)) | fout[bloc >> 3];
    bloc = bloc + 1;
}

void __cdecl Huff_offsetTransmit(huff_t *huff, int ch, unsigned __int8 *fout, int *offset)
{
    bloc = *offset;
    huffman_send(huff->loc[ch], 0, fout);
    *offset = bloc;
}

void __cdecl Huff_Init(huffman_t *huff)
{
    Com_Memset((unsigned int *)huff, 0, 19476);
    huff->compressDecompress.loc[256] = &huff->compressDecompress.nodeList[huff->compressDecompress.blocNode++];
    huff->compressDecompress.tree = huff->compressDecompress.loc[256];
    huff->compressDecompress.tree->symbol = 256;
    huff->compressDecompress.tree->weight = 0;
    huff->compressDecompress.tree->parent = 0;
    huff->compressDecompress.tree->left = 0;
    huff->compressDecompress.tree->right = 0;
}

nodetype *__cdecl Huff_initNode(huff_t *huff, int ch, int weight)
{
    nodetype *tnode; // [esp+0h] [ebp-4h]

    tnode = &huff->nodeList[huff->blocNode++];
    tnode->symbol = ch;
    tnode->weight = weight;
    tnode->left = 0;
    tnode->right = 0;
    tnode->parent = 0;
    huff->loc[ch] = tnode;
    return tnode;
}

int __cdecl nodeCmp(const void *left, const void *right)
{
    const nodetype *l = *(const nodetype *const *)left;
    const nodetype *r = *(const nodetype *const *)right;
    return l->weight - r->weight;
}

// BOZportable: the Huffman tree used for every network message is built by sorting nodes by weight, and msg_hData has
// equal weights (0x9b/0xcd, 0xe4/0xe7). The order of equal nodes is up to the sort, and each C library breaks ties its own
// way: built with Apple's qsort, a Mac gave 0xe4 and 0xe7 each other's codes, so a Mac and a Windows game could not read
// each other's packets (gamestate failed with "bad command byte"). Every platform sorts here with the algorithm of the
// Microsoft C runtime's qsort (what retail BlackOps.exe and the Windows builds use), so all builds make the same tree.
static void Huff_SortSwap(nodetype **a, nodetype **b)
{
    nodetype *t = *a;
    *a = *b;
    *b = t;
}

static int Huff_SortCmp(nodetype *const *a, nodetype *const *b)
{
    return (*a)->weight - (*b)->weight;
}

// small ranges: repeatedly move the largest (the last of equal largest found first) to the end
static void Huff_SortShort(nodetype **lo, nodetype **hi)
{
    while ( hi > lo )
    {
        nodetype **max = lo;
        for ( nodetype **p = lo + 1; p <= hi; ++p )
        {
            if ( Huff_SortCmp(p, max) > 0 )
                max = p;
        }
        Huff_SortSwap(max, hi);
        --hi;
    }
}

static void Huff_Sort(nodetype **base, int num)
{
    nodetype **lostk[64];
    nodetype **histk[64];
    int sp = 0;
    if ( num < 2 )
        return;
    nodetype **lo = base;
    nodetype **hi = base + num - 1;
    for ( ;; )
    {
        const int size = (int)(hi - lo) + 1;
        if ( size <= 8 )
        {
            Huff_SortShort(lo, hi);
        }
        else
        {
            // median of three, then partition around the middle element
            nodetype **mid = lo + size / 2;
            if ( Huff_SortCmp(lo, mid) > 0 )
                Huff_SortSwap(lo, mid);
            if ( Huff_SortCmp(lo, hi) > 0 )
                Huff_SortSwap(lo, hi);
            if ( Huff_SortCmp(mid, hi) > 0 )
                Huff_SortSwap(mid, hi);
            nodetype **loguy = lo;
            nodetype **higuy = hi;
            for ( ;; )
            {
                if ( mid > loguy )
                {
                    do
                        ++loguy;
                    while ( loguy < mid && Huff_SortCmp(loguy, mid) <= 0 );
                }
                if ( mid <= loguy )
                {
                    do
                        ++loguy;
                    while ( loguy <= hi && Huff_SortCmp(loguy, mid) <= 0 );
                }
                do
                    --higuy;
                while ( higuy > mid && Huff_SortCmp(higuy, mid) > 0 );
                if ( higuy < loguy )
                    break;
                Huff_SortSwap(loguy, higuy);
                if ( mid == higuy )
                    mid = loguy;
            }
            ++higuy;
            if ( mid < higuy )
            {
                do
                    --higuy;
                while ( higuy > mid && Huff_SortCmp(higuy, mid) == 0 );
            }
            if ( mid >= higuy )
            {
                do
                    --higuy;
                while ( higuy > lo && Huff_SortCmp(higuy, mid) == 0 );
            }
            // the smaller side is sorted next, the larger one waits on the stack
            if ( higuy - lo >= hi - loguy )
            {
                if ( lo < higuy )
                {
                    lostk[sp] = lo;
                    histk[sp] = higuy;
                    ++sp;
                }
                if ( loguy < hi )
                {
                    lo = loguy;
                    continue;
                }
            }
            else
            {
                if ( loguy < hi )
                {
                    lostk[sp] = loguy;
                    histk[sp] = hi;
                    ++sp;
                }
                if ( lo < higuy )
                {
                    hi = higuy;
                    continue;
                }
            }
        }
        if ( --sp < 0 )
            return;
        lo = lostk[sp];
        hi = histk[sp];
    }
}

void __cdecl Huff_BuildFromData(huff_t *huff, const int *msg_hData)
{
    nodetype *inited; // eax
    nodetype *v3; // eax
    nodetype *v4; // eax
    int numNodes; // [esp+0h] [ebp-410h]
    nodetype *heap[256]; // [esp+8h] [ebp-408h] BYREF
    int i; // [esp+408h] [ebp-8h]
    int heapHead; // [esp+40Ch] [ebp-4h]

    numNodes = 256;
    heapHead = 0;
    for ( i = 0; i < 256; ++i )
    {
        inited = Huff_initNode(huff, i, msg_hData[i]);
        heap[i] = inited;
    }
    Huff_Sort(heap, 256);
    v3 = Huff_initNode(huff, 257, 1);
    v3->left = huff->tree;
    v3->right = heap[0];
    v3->left->parent = v3;
    v3->right->parent = v3;
    v3->weight = v3->right->weight + v3->left->weight;
    heap[0] = v3;
    while ( numNodes > 1 )
    {
        Huff_Sort(&heap[heapHead], 256 - heapHead);
        v4 = Huff_initNode(huff, 257, 1);
        v4->left = heap[heapHead];
        v4->right = heap[heapHead + 1];
        v4->left->parent = v4;
        v4->right->parent = v4;
        v4->weight = v4->right->weight + v4->left->weight;
        heap[++heapHead] = v4;
        --numNodes;
    }
    huff->tree = heap[heapHead];
}

