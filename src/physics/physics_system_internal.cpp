#include "physics_system_internal.h"
#include "phys_assert.h"
#include "phys_util.h"
#include "phys_mem_new.h"

#include <new>
#include <tl/tl_system.h>
#include "phys_constraint_solver_multithreaded.h"

physics_system *g_physics_system;

void __cdecl rbint::take_last_step(user_rigid_body *rb)
{
    const phys_mat44 *m_dictator; // eax

    if ( (rb->m_flags & 0x20) == 0
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 75,
                 "rb->is_user_rigid_body()",
                 "") )
    {
        __debugbreak();
    }
    if ( !rb->m_dictator
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 76,
                 "rb->m_dictator",
                 "") )
    {
        __debugbreak();
    }
    m_dictator = rb->m_dictator;
    rb->m_mat.x.x = m_dictator->x.x;
    rb->m_mat.x.y = m_dictator->x.y;
    rb->m_mat.x.z = m_dictator->x.z;
    rb->m_mat.y.x = m_dictator->y.x;
    rb->m_mat.y.y = m_dictator->y.y;
    rb->m_mat.y.z = m_dictator->y.z;
    rb->m_mat.z.x = m_dictator->z.x;
    rb->m_mat.z.y = m_dictator->z.y;
    rb->m_mat.z.z = m_dictator->z.z;
    rb->m_mat.w.x = m_dictator->w.x;
    rb->m_mat.w.y = m_dictator->w.y;
    rb->m_mat.w.z = m_dictator->w.z;
}

void __cdecl IPN_merge(rigid_body *dest, rigid_body *source)
{
    rigid_body *m_next_node; // eax

    if ( dest->m_partition_node.m_partition_head != dest
        && _tlAssert("source/physics_system_internal.cpp", 186, "GIPN(dest)->m_partition_head == dest", "") )
    {
        __debugbreak();
    }
    if ( source->m_partition_node.m_partition_head != source
        && _tlAssert(
                 "source/physics_system_internal.cpp",
                 187,
                 "GIPN(source)->m_partition_head == source",
                 "") )
    {
        __debugbreak();
    }
    if ( dest == source && _tlAssert("source/physics_system_internal.cpp", 188, "dest != source", "") )
        __debugbreak();
    dest->m_partition_node.m_partition_tail->m_partition_node.m_next_node = source;
    dest->m_partition_node.m_partition_tail = source->m_partition_node.m_partition_tail;
    dest->m_partition_node.m_partition_size += source->m_partition_node.m_partition_size;
    m_next_node = source;
    do
    {
        m_next_node->m_partition_node.m_partition_head = dest->m_partition_node.m_partition_head;
        m_next_node = m_next_node->m_partition_node.m_next_node;
    }
    while ( m_next_node );
    source->m_partition_node.m_partition_tail = 0;
    source->m_partition_node.m_partition_size = 0;
}

void __cdecl rigid_body_island_qsort(Ptr32<rigid_body> *list, int list_count)
{
    rigid_body *v2; // ecx
    Ptr32<rigid_body> *v3; // esi
    Ptr32<rigid_body> *v4; // edi
    unsigned int i; // eax
    rigid_body *v6; // ecx
    unsigned int v7; // ecx
    int v8; // esi
    Ptr32<rigid_body> *last; // [esp+4h] [ebp-4h]

    if ( list_count >= 3 )
    {
        v3 = list;
        rigid_body_island_qsort(list, list_count / 2);
        rigid_body_island_qsort(&list[list_count / 2], list_count - list_count / 2);
        v4 = &list[list_count / 2];
        last = &list[list_count];
        Ptr32<rigid_body> *i_rb = v4 - 1;
        for ( ; v4 < last; ++v4 )
        {
            v6 = *i_rb;
            if ( (*v4)->m_partition_node.m_partition_size <= (*i_rb)->m_partition_node.m_partition_size )
                break;
            *i_rb = *v4;
            *v4 = v6;
            Ptr32<rigid_body> *v7_rb = i_rb - 1;
            if ( i_rb > v3 )
            {
                while ( 1 )
                {
                    rigid_body *v8_rb = *v7_rb;
                    if ( (*i_rb)->m_partition_node.m_partition_size <= (*v7_rb)->m_partition_node.m_partition_size )
                        break;
                    *v7_rb = *i_rb;
                    *i_rb = v8_rb;
                    v3 = list;
                    i_rb = v7_rb;
                    --v7_rb;
                    if ( i_rb <= list )
                        goto LABEL_12;
                }
                v3 = list;
            }
LABEL_12:
            i_rb = v4;
        }
    }
    else if ( list_count == 2 )
    {
        v2 = *list;
        if ( list[1]->m_partition_node.m_partition_size > (*list)->m_partition_node.m_partition_size )
        {
            *list = list[1];
            list[1] = v2;
        }
    }
}

void __cdecl merge_sort(rigid_body_constraint_contact **list, int list_count)
{
    rigid_body_constraint_contact *v2; // ecx
    rigid_body_constraint_contact **v3; // esi
    rigid_body_constraint_contact **v4; // edi
    unsigned int i; // eax
    rigid_body_constraint_contact *v6; // ecx
    unsigned int v7; // ecx
    int v8; // esi
    rigid_body_constraint_contact **last; // [esp+4h] [ebp-4h]

    if ( list_count >= 3 )
    {
        v3 = list;
        merge_sort(list, list_count / 2);
        merge_sort(&list[list_count / 2], list_count - list_count / 2);
        v4 = &list[list_count / 2];
        last = &list[list_count];
        rigid_body_constraint_contact **i_c = v4 - 1;
        for ( ; v4 < last; ++v4 )
        {
            v6 = *i_c;
            if ( (*v4)->m_solver_priority >= (*i_c)->m_solver_priority )
                break;
            *i_c = *v4;
            *v4 = v6;
            rigid_body_constraint_contact **v7_c = i_c - 1;
            if ( i_c > v3 )
            {
                while ( 1 )
                {
                    rigid_body_constraint_contact *v8_c = *v7_c;
                    if ( (*i_c)->m_solver_priority >= (*v7_c)->m_solver_priority )
                        break;
                    *v7_c = *i_c;
                    *i_c = v8_c;
                    v3 = list;
                    i_c = v7_c;
                    --v7_c;
                    if ( i_c <= list )
                        goto LABEL_12;
                }
                v3 = list;
            }
LABEL_12:
            i_c = v4;
        }
    }
    else if ( list_count == 2 )
    {
        v2 = *list;
        if ( list[1]->m_solver_priority < (*list)->m_solver_priority )
        {
            *list = list[1];
            list[1] = v2;
        }
    }
}

void __cdecl IPN_verify_rigid_bodies(rigid_body *rb_partition_head)
{
    rigid_body_constraint_point *i; // esi
    rigid_body_constraint_hinge *j; // esi
    rigid_body *b1; // eax
    unsigned int m_flags; // ecx
    char *p_m_partition_head; // eax
    rigid_body *b2; // eax
    unsigned int v7; // ecx
    char *v8; // eax
    rigid_body_constraint_distance *k; // esi
    rigid_body *v10; // eax
    unsigned int v11; // ecx
    char *v12; // eax
    rigid_body *v13; // eax
    unsigned int v14; // ecx
    char *v15; // eax
    rigid_body_constraint_ragdoll *m; // esi
    rigid_body *v17; // eax
    unsigned int v18; // ecx
    char *v19; // eax
    rigid_body *v20; // eax
    unsigned int v21; // ecx
    char *v22; // eax
    rigid_body_constraint_wheel *n; // esi
    rigid_body *v24; // eax
    unsigned int v25; // ecx
    char *v26; // eax
    rigid_body *v27; // eax
    unsigned int v28; // ecx
    char *v29; // eax
    rigid_body_constraint_angular_actuator *ii; // esi
    rigid_body *v31; // eax
    unsigned int v32; // ecx
    char *v33; // eax
    rigid_body *v34; // eax
    unsigned int v35; // ecx
    char *v36; // eax
    rigid_body_constraint_upright *jj; // esi
    rigid_body *v38; // eax
    unsigned int v39; // ecx
    char *v40; // eax
    rigid_body *v41; // eax
    unsigned int v42; // ecx
    char *v43; // eax
    rigid_body_constraint_custom_orientation *kk; // esi
    rigid_body *v45; // eax
    unsigned int v46; // ecx
    char *v47; // eax
    rigid_body *v48; // eax
    unsigned int v49; // ecx
    char *v50; // eax
    rigid_body_constraint_custom_path *mm; // esi
    rigid_body *v52; // eax
    unsigned int v53; // ecx
    char *v54; // eax
    rigid_body *v55; // eax
    unsigned int v56; // ecx
    char *v57; // eax
    rigid_body_constraint_contact *nn; // esi
    rigid_body *v59; // eax
    unsigned int v60; // ecx
    char *v61; // eax
    rigid_body *v62; // eax
    unsigned int v63; // ecx
    char *v64; // eax

    if ( rb_partition_head->m_partition_node.m_partition_head != rb_partition_head
        && _tlAssert(
                 "source/physics_system_internal.cpp",
                 174,
                 "GIPN(rb_partition_head)->m_partition_head == rb_partition_head",
                 "") )
    {
        __debugbreak();
    }
    for ( i = rb_partition_head->m_partition_node.m_rbc_point_first; i; i = (rigid_body_constraint_point *)i->m_next )
    {
        g_physics_system->validate_member((environment_rigid_body *)i->b1);
        g_physics_system->validate_member((environment_rigid_body *)i->b2);
    }
    for ( j = rb_partition_head->m_partition_node.m_rbc_hinge_first; j; j = (rigid_body_constraint_hinge *)j->m_next )
    {
        b1 = j->b1;
        if ( j->b1 )
        {
            m_flags = b1->m_flags;
            if ( (m_flags & 0x10) != 0 )
            {
                if ( b1 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                p_m_partition_head = (char *)&b1[-1].m_partition_node.m_partition_head;
                if ( (m_flags & 0x20) != 0 )
                    PMM_VALIDATE(p_m_partition_head, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(p_m_partition_head, 0x180u, 0x10u);
            }
        }
        b2 = j->b2;
        if ( b2 )
        {
            v7 = b2->m_flags;
            if ( (v7 & 0x10) != 0 )
            {
                if ( b2 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v8 = (char *)&b2[-1].m_partition_node.m_partition_head;
                if ( (v7 & 0x20) != 0 )
                    PMM_VALIDATE(v8, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v8, 0x180u, 0x10u);
            }
        }
    }
    for ( k = rb_partition_head->m_partition_node.m_rbc_dist_first; k; k = (rigid_body_constraint_distance *)k->m_next )
    {
        v10 = k->b1;
        if ( k->b1 )
        {
            v11 = v10->m_flags;
            if ( (v11 & 0x10) != 0 )
            {
                if ( v10 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v12 = (char *)&v10[-1].m_partition_node.m_partition_head;
                if ( (v11 & 0x20) != 0 )
                    PMM_VALIDATE(v12, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v12, 0x180u, 0x10u);
            }
        }
        v13 = k->b2;
        if ( v13 )
        {
            v14 = v13->m_flags;
            if ( (v14 & 0x10) != 0 )
            {
                if ( v13 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v15 = (char *)&v13[-1].m_partition_node.m_partition_head;
                if ( (v14 & 0x20) != 0 )
                    PMM_VALIDATE(v15, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v15, 0x180u, 0x10u);
            }
        }
    }
    for ( m = rb_partition_head->m_partition_node.m_rbc_ragdoll_first; m; m = (rigid_body_constraint_ragdoll *)m->m_next )
    {
        v17 = m->b1;
        if ( m->b1 )
        {
            v18 = v17->m_flags;
            if ( (v18 & 0x10) != 0 )
            {
                if ( v17 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v19 = (char *)&v17[-1].m_partition_node.m_partition_head;
                if ( (v18 & 0x20) != 0 )
                    PMM_VALIDATE(v19, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v19, 0x180u, 0x10u);
            }
        }
        v20 = m->b2;
        if ( v20 )
        {
            v21 = v20->m_flags;
            if ( (v21 & 0x10) != 0 )
            {
                if ( v20 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v22 = (char *)&v20[-1].m_partition_node.m_partition_head;
                if ( (v21 & 0x20) != 0 )
                    PMM_VALIDATE(v22, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v22, 0x180u, 0x10u);
            }
        }
    }
    for ( n = rb_partition_head->m_partition_node.m_rbc_wheel_first; n; n = (rigid_body_constraint_wheel *)n->m_next )
    {
        v24 = n->b1;
        if ( n->b1 )
        {
            v25 = v24->m_flags;
            if ( (v25 & 0x10) != 0 )
            {
                if ( v24 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v26 = (char *)&v24[-1].m_partition_node.m_partition_head;
                if ( (v25 & 0x20) != 0 )
                    PMM_VALIDATE(v26, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v26, 0x180u, 0x10u);
            }
        }
        v27 = n->b2;
        if ( v27 )
        {
            v28 = v27->m_flags;
            if ( (v28 & 0x10) != 0 )
            {
                if ( v27 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v29 = (char *)&v27[-1].m_partition_node.m_partition_head;
                if ( (v28 & 0x20) != 0 )
                    PMM_VALIDATE(v29, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v29, 0x180u, 0x10u);
            }
        }
    }
    for ( ii = rb_partition_head->m_partition_node.m_rbc_angular_actuator_first;
                ii;
                ii = (rigid_body_constraint_angular_actuator *)ii->m_next )
    {
        v31 = ii->b1;
        if ( ii->b1 )
        {
            v32 = v31->m_flags;
            if ( (v32 & 0x10) != 0 )
            {
                if ( v31 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v33 = (char *)&v31[-1].m_partition_node.m_partition_head;
                if ( (v32 & 0x20) != 0 )
                    PMM_VALIDATE(v33, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v33, 0x180u, 0x10u);
            }
        }
        v34 = ii->b2;
        if ( v34 )
        {
            v35 = v34->m_flags;
            if ( (v35 & 0x10) != 0 )
            {
                if ( v34 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v36 = (char *)&v34[-1].m_partition_node.m_partition_head;
                if ( (v35 & 0x20) != 0 )
                    PMM_VALIDATE(v36, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v36, 0x180u, 0x10u);
            }
        }
    }
    for ( jj = rb_partition_head->m_partition_node.m_rbc_upright_first; jj; jj = (rigid_body_constraint_upright *)jj->m_next )
    {
        v38 = jj->b1;
        if ( jj->b1 )
        {
            v39 = v38->m_flags;
            if ( (v39 & 0x10) != 0 )
            {
                if ( v38 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v40 = (char *)&v38[-1].m_partition_node.m_partition_head;
                if ( (v39 & 0x20) != 0 )
                    PMM_VALIDATE(v40, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v40, 0x180u, 0x10u);
            }
        }
        v41 = jj->b2;
        if ( v41 )
        {
            v42 = v41->m_flags;
            if ( (v42 & 0x10) != 0 )
            {
                if ( v41 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v43 = (char *)&v41[-1].m_partition_node.m_partition_head;
                if ( (v42 & 0x20) != 0 )
                    PMM_VALIDATE(v43, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v43, 0x180u, 0x10u);
            }
        }
    }
    for ( kk = rb_partition_head->m_partition_node.m_rbc_custom_orientation_first;
                kk;
                kk = (rigid_body_constraint_custom_orientation *)kk->m_next )
    {
        v45 = kk->b1;
        if ( kk->b1 )
        {
            v46 = v45->m_flags;
            if ( (v46 & 0x10) != 0 )
            {
                if ( v45 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v47 = (char *)&v45[-1].m_partition_node.m_partition_head;
                if ( (v46 & 0x20) != 0 )
                    PMM_VALIDATE(v47, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v47, 0x180u, 0x10u);
            }
        }
        v48 = kk->b2;
        if ( v48 )
        {
            v49 = v48->m_flags;
            if ( (v49 & 0x10) != 0 )
            {
                if ( v48 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v50 = (char *)&v48[-1].m_partition_node.m_partition_head;
                if ( (v49 & 0x20) != 0 )
                    PMM_VALIDATE(v50, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v50, 0x180u, 0x10u);
            }
        }
    }
    for ( mm = rb_partition_head->m_partition_node.m_rbc_custom_path_first;
                mm;
                mm = (rigid_body_constraint_custom_path *)mm->m_next )
    {
        v52 = mm->b1;
        if ( mm->b1 )
        {
            v53 = v52->m_flags;
            if ( (v53 & 0x10) != 0 )
            {
                if ( v52 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v54 = (char *)&v52[-1].m_partition_node.m_partition_head;
                if ( (v53 & 0x20) != 0 )
                    PMM_VALIDATE(v54, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v54, 0x180u, 0x10u);
            }
        }
        v55 = mm->b2;
        if ( v55 )
        {
            v56 = v55->m_flags;
            if ( (v56 & 0x10) != 0 )
            {
                if ( v55 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v57 = (char *)&v55[-1].m_partition_node.m_partition_head;
                if ( (v56 & 0x20) != 0 )
                    PMM_VALIDATE(v57, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v57, 0x180u, 0x10u);
            }
        }
    }
    for ( nn = rb_partition_head->m_partition_node.m_rbc_contact_first; nn; nn = (rigid_body_constraint_contact *)nn->m_next )
    {
        v59 = nn->b1;
        if ( nn->b1 )
        {
            v60 = v59->m_flags;
            if ( (v60 & 0x10) != 0 )
            {
                if ( v59 != &g_physics_system->m_environment_rigid_body
                    && _tlAssert(
                             "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                             73,
                             "rb == &m_environment_rigid_body",
                             "") )
                {
                    __debugbreak();
                }
            }
            else
            {
                v61 = (char *)&v59[-1].m_partition_node.m_partition_head;
                if ( (v60 & 0x20) != 0 )
                    PMM_VALIDATE(v61, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v61, 0x180u, 0x10u);
            }
        }
        v62 = nn->b2;
        if ( v62 )
        {
            v63 = v62->m_flags;
            if ( (v63 & 0x10) != 0 )
            {
                if ( v62 != &g_physics_system->m_environment_rigid_body )
                {
                    if ( _tlAssert(
                                 "C:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\physics_system_internal.h",
                                 73,
                                 "rb == &m_environment_rigid_body",
                                 "") )
                    {
                        __debugbreak();
                    }
                }
            }
            else
            {
                v64 = (char *)&v62[-1].m_partition_node.m_partition_head;
                if ( (v63 & 0x20) != 0 )
                    PMM_VALIDATE(v64, 0x1D0u, 0x10u);
                else
                    PMM_VALIDATE(v64, 0x180u, 0x10u);
            }
        }
    }
}

void __thiscall physics_system::generate_partitions_and_stuff(phys_transient_allocator *transient_buffer)
{
    phys_free_list<user_rigid_body>::T_internal_base *m_next_T_internal; // eax
    phys_free_list<user_rigid_body> *p_m_list_user_rigid_body; // ecx
    phys_free_list<rigid_body>::T_internal_base *v5; // ecx
    phys_free_list<rigid_body> *j; // edx
    phys_free_list<rigid_body_constraint_point>::T_internal_base *v7; // esi
    int *p_m_list_island_count; // edi
    phys_free_list<rigid_body_constraint_point>::T_internal_base *m_prev_T_internal; // ecx
    phys_free_list<rigid_body_constraint_point>::T_internal_base *v10; // ecx
    phys_free_list<rigid_body_constraint_hinge>::T_internal_base *k; // esi
    phys_free_list<rigid_body_constraint_hinge>::T_internal_base *v12; // ecx
    phys_free_list<rigid_body_constraint_hinge>::T_internal_base *v13; // ecx
    phys_free_list<rigid_body_constraint_distance>::T_internal_base *m; // esi
    phys_free_list<rigid_body_constraint_distance>::T_internal_base *v15; // ecx
    phys_free_list<rigid_body_constraint_distance>::T_internal_base *v16; // ecx
    phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *n; // esi
    phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *v18; // ecx
    phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *v19; // ecx
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *ii; // esi
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *v21; // ecx
    const rigid_body_constraint *v22; // eax
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *v23; // ecx
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *v24; // ecx
    phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *jj; // esi
    phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *v26; // ecx
    phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *v27; // ecx
    phys_free_list<rigid_body_constraint_upright>::T_internal_base *kk; // esi
    phys_free_list<rigid_body_constraint_upright>::T_internal_base *v29; // ecx
    phys_free_list<rigid_body_constraint_upright>::T_internal_base *v30; // ecx
    phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *mm; // esi
    phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *v32; // ecx
    phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *v33; // ecx
    phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *nn; // esi
    phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *v35; // ecx
    phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *v36; // ecx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *i1; // ebx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v38; // eax
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v39; // esi
    int i2; // edx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v41; // eax
    int i3; // ecx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v43; // eax
    phys_free_list<rigid_body> *i4; // ebx
    phys_free_list<rigid_body_constraint_point> *i5; // ebx
    rigid_body_constraint_point *v46; // eax
    float v47; // eax
    float x; // edi
    rigid_body_constraint_point *v49; // eax
    physics_system *v50; // eax
    phys_free_list<rigid_body_constraint_hinge> *i6; // ebx
    rigid_body_constraint_hinge *v52; // eax
    float v53; // eax
    float v54; // edi
    rigid_body_constraint_hinge *v55; // eax
    phys_free_list<rigid_body_constraint_distance> *v56; // ebx
    rigid_body_constraint_distance *v57; // eax
    float v58; // eax
    float m_min_distance; // edi
    rigid_body_constraint_distance *v60; // eax
    phys_free_list<rigid_body_constraint_ragdoll> *v61; // ebx
    rigid_body_constraint_ragdoll *v62; // eax
    unsigned int v63; // eax
    unsigned int m_flags; // edi
    rigid_body_constraint_ragdoll *v65; // eax
    phys_free_list<rigid_body_constraint_wheel> *v66; // ebx
    rigid_body_constraint_wheel *v67; // eax
    float v68; // eax
    float m_pitch_stability_factor; // edi
    rigid_body_constraint_wheel *v70; // eax
    phys_free_list<rigid_body_constraint_angular_actuator> *v71; // ebx
    rigid_body_constraint_angular_actuator *v72; // eax
    float v73; // eax
    float v74; // edi
    rigid_body_constraint_angular_actuator *v75; // eax
    phys_free_list<rigid_body_constraint_upright> *v76; // ebx
    rigid_body_constraint_upright *v77; // eax
    float v78; // eax
    float m_pulse_sum; // edi
    rigid_body_constraint_upright *v80; // eax
    phys_free_list<rigid_body_constraint_custom_orientation> *v81; // ebx
    int m_list_count; // eax
    int v83; // eax
    int v84; // edi
    int m_list_count_high_water; // eax
    phys_free_list<rigid_body_constraint_custom_path> *v86; // ebx
    rigid_body_constraint_custom_path *v87; // eax
    float v88; // eax
    float v89; // edi
    rigid_body_constraint_custom_path *v90; // eax
    phys_free_list<rigid_body_constraint_contact> *v91; // ebx
    int v92; // eax
    int v93; // eax
    int v94; // edi
    int v95; // eax
    int m_list_island_count; // eax
    phys_free_list<rigid_body>::T_internal_base *v97; // eax
    int v98; // ebx
    rigid_body *v99; // edi
    physics_system *i; // [esp+Ch] [ebp-4h]
    int i7; // [esp+18h] [ebp+8h]

    this->m_environment_rigid_body.m_constraint_count = 0;
    this->m_environment_rigid_body.m_contact_count = 0;
    m_next_T_internal = this->m_list_user_rigid_body.m_dummy_head.m_next_T_internal;
    p_m_list_user_rigid_body = &this->m_list_user_rigid_body;
    i = this;
    for (this->m_environment_rigid_body.m_partition_node.m_partition_head = 0;
        p_m_list_user_rigid_body != (phys_free_list<user_rigid_body> *)m_next_T_internal;
        m_next_T_internal = m_next_T_internal->m_next_T_internal)
    {
        m_next_T_internal[35].m_prev_T_internal = 0;
        m_next_T_internal[35].m_next_T_internal = 0;
        m_next_T_internal[44].m_prev_T_internal = 0;
    }
    v5 = this->m_list_rigid_body.m_dummy_head.m_next_T_internal;
    for (j = &this->m_list_rigid_body; j != (phys_free_list<rigid_body> *)v5; v5 = v5->m_next_T_internal)
    {
        v5[35].m_prev_T_internal = 0;
        v5[35].m_next_T_internal = 0;
        v5[44].m_prev_T_internal = v5 + 2;
        v5[44].m_next_T_internal = v5 + 2;
        v5[45].m_prev_T_internal = 0;
        bo1_raw32(v5[45].m_next_T_internal) = 1; // m_partition_size
    }
    v7 = i->m_list_rbc_point.m_dummy_head.m_next_T_internal;
    p_m_list_island_count = &i->m_list_island_count;
    for (i->m_list_island_count = i->m_list_rigid_body.m_list_count;
        &i->m_list_rbc_point != (phys_free_list<rigid_body_constraint_point> *)v7;
        v7 = v7->m_next_T_internal)
    {
        m_prev_T_internal = v7[2].m_prev_T_internal;
        if (m_prev_T_internal)
            ++bo1_raw32(m_prev_T_internal[33].m_prev_T_internal); // count in a pointer-typed slot
        v10 = v7[2].m_next_T_internal;
        if (v10)
            ++bo1_raw32(v10[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&v7[2], p_m_list_island_count);
    }
    for (k = i->m_list_rbc_hinge.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_hinge != (phys_free_list<rigid_body_constraint_hinge> *)k;
        k = k->m_next_T_internal)
    {
        v12 = k[2].m_prev_T_internal;
        if (v12)
            ++bo1_raw32(v12[33].m_prev_T_internal); // count in a pointer-typed slot
        v13 = k[2].m_next_T_internal;
        if (v13)
            ++bo1_raw32(v13[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&k[2], p_m_list_island_count);
    }
    for (m = i->m_list_rbc_dist.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_dist != (phys_free_list<rigid_body_constraint_distance> *)m;
        m = m->m_next_T_internal)
    {
        v15 = m[2].m_prev_T_internal;
        if (v15)
            ++bo1_raw32(v15[33].m_prev_T_internal); // count in a pointer-typed slot
        v16 = m[2].m_next_T_internal;
        if (v16)
            ++bo1_raw32(v16[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&m[2], p_m_list_island_count);
    }
    for (n = i->m_list_rbc_ragdoll.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_ragdoll != (phys_free_list<rigid_body_constraint_ragdoll> *)n;
        n = n->m_next_T_internal)
    {
        v18 = n[2].m_prev_T_internal;
        if (v18)
            ++bo1_raw32(v18[33].m_prev_T_internal); // count in a pointer-typed slot
        v19 = n[2].m_next_T_internal;
        if (v19)
            ++bo1_raw32(v19[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&n[2], p_m_list_island_count);
    }
    for (ii = i->m_list_rbc_wheel.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_wheel != (phys_free_list<rigid_body_constraint_wheel> *)ii;
        ii = ii->m_next_T_internal)
    {
        v21 = ii[2].m_prev_T_internal;
        v22 = (const rigid_body_constraint *)&ii[2];
        if (v21)
            ++bo1_raw32(v21[33].m_prev_T_internal); // count in a pointer-typed slot
        v23 = ii[2].m_next_T_internal;
        if (v23)
            ++bo1_raw32(v23[33].m_prev_T_internal); // count in a pointer-typed slot
        if (((int)(intptr_t)ii[24].m_prev_T_internal & 1) != 0)
        {
            if (v22->b1)
                ++v22->b1->m_contact_count;
            v24 = ii[2].m_next_T_internal;
            if (v24)
                ++bo1_raw32(v24[33].m_next_T_internal); // count in a pointer-typed slot
        }
        IPN_partition_process(v22, p_m_list_island_count);
    }
    for (jj = i->m_list_rbc_angular_actuator.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_angular_actuator != (phys_free_list<rigid_body_constraint_angular_actuator> *)jj;
        jj = jj->m_next_T_internal)
    {
        v26 = jj[2].m_prev_T_internal;
        if (v26)
            ++bo1_raw32(v26[33].m_prev_T_internal); // count in a pointer-typed slot
        v27 = jj[2].m_next_T_internal;
        if (v27)
            ++bo1_raw32(v27[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&jj[2], p_m_list_island_count);
    }
    for (kk = i->m_list_rbc_upright.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_upright != (phys_free_list<rigid_body_constraint_upright> *)kk;
        kk = kk->m_next_T_internal)
    {
        v29 = kk[2].m_prev_T_internal;
        if (v29)
            ++bo1_raw32(v29[33].m_prev_T_internal); // count in a pointer-typed slot
        v30 = kk[2].m_next_T_internal;
        if (v30)
            ++bo1_raw32(v30[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&kk[2], p_m_list_island_count);
    }
    for (mm = i->m_list_rbc_custom_orientation.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_custom_orientation != (phys_free_list<rigid_body_constraint_custom_orientation> *)mm;
        mm = mm->m_next_T_internal)
    {
        v32 = mm[1].m_prev_T_internal;
        if (v32)
            ++bo1_raw32(v32[33].m_prev_T_internal); // count in a pointer-typed slot
        v33 = mm[1].m_next_T_internal;
        if (v33)
            ++bo1_raw32(v33[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&mm[1], p_m_list_island_count);
    }
    for (nn = i->m_list_rbc_custom_path.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_custom_path != (phys_free_list<rigid_body_constraint_custom_path> *)nn;
        nn = nn->m_next_T_internal)
    {
        v35 = nn[2].m_prev_T_internal;
        if (v35)
            ++bo1_raw32(v35[33].m_prev_T_internal); // count in a pointer-typed slot
        v36 = nn[2].m_next_T_internal;
        if (v36)
            ++bo1_raw32(v36[33].m_prev_T_internal); // count in a pointer-typed slot
        IPN_partition_process((const rigid_body_constraint *)&nn[2], p_m_list_island_count);
    }
    for (i1 = i->m_list_rbc_contact.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_contact != (phys_free_list<rigid_body_constraint_contact> *)i1;
        i1 = i1->m_next_T_internal)
    {
        v38 = i1[2].m_next_T_internal;
        v39 = i1 + 1;
        for (i2 = 0; v38; v38 = v38[6].m_prev_T_internal)
            i2 += (int)bo1_raw32(v38[4].m_prev_T_internal);
        v41 = i1[3].m_prev_T_internal;
        for (i3 = 0; v41; v41 = v41[6].m_prev_T_internal)
            i3 += (int)bo1_raw32(v41[4].m_prev_T_internal);
        if (i3 <= i2)
            i3 = i2;
        if (v39->m_prev_T_internal)
            bo1_raw32(v39->m_prev_T_internal[33].m_next_T_internal) += i3; // m_contact_count
        v43 = i1[1].m_next_T_internal;
        if (v43)
            bo1_raw32(v43[33].m_next_T_internal) += i3; // m_contact_count
        IPN_partition_process((const rigid_body_constraint *)&i1[1], &i->m_list_island_count);
    }
    for (phys_free_list<rigid_body>::T_internal_base *node = i->m_list_rigid_body.m_dummy_head.m_next_T_internal;
        &i->m_list_rigid_body.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body *rb = &((phys_free_list<rigid_body>::T_internal *)node)->m_data;
        if (rb->m_partition_node.m_partition_size > 0)
        {
            if (rb->m_partition_node.m_partition_head != rb
                && _tlAssert(
                    "source/physics_system_internal.cpp",
                    141,
                    "GIPN(rb_partition_head)->m_partition_head == rb_partition_head",
                    ""))
            {
                __debugbreak();
            }
            rb->m_partition_node.m_rbc_point_first = 0;
            rb->m_partition_node.m_rbc_hinge_first = 0;
            rb->m_partition_node.m_rbc_dist_first = 0;
            rb->m_partition_node.m_rbc_ragdoll_first = 0;
            rb->m_partition_node.m_rbc_wheel_first = 0;
            rb->m_partition_node.m_rbc_angular_actuator_first = 0;
            rb->m_partition_node.m_rbc_upright_first = 0;
            rb->m_partition_node.m_rbc_custom_orientation_first = 0;
            rb->m_partition_node.m_rbc_custom_path_first = 0;
            rb->m_partition_node.m_rbc_contact_first = 0;
        }
    }
    for (phys_free_list<rigid_body_constraint_point>::T_internal_base *node = i->m_list_rbc_point.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_point.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_point *rbc = &((phys_free_list<rigid_body_constraint_point>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_point_first;
        head->m_partition_node.m_rbc_point_first = rbc;
    }
    v50 = i;
    for (phys_free_list<rigid_body_constraint_hinge>::T_internal_base *node = i->m_list_rbc_hinge.m_dummy_head.m_next_T_internal;
        &i->m_list_rbc_hinge.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_hinge *rbc = &((phys_free_list<rigid_body_constraint_hinge>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_hinge_first;
        head->m_partition_node.m_rbc_hinge_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_distance>::T_internal_base *node = v50->m_list_rbc_dist.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_dist.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_distance *rbc = &((phys_free_list<rigid_body_constraint_distance>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_dist_first;
        head->m_partition_node.m_rbc_dist_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *node = v50->m_list_rbc_ragdoll.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_ragdoll.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_ragdoll *rbc = &((phys_free_list<rigid_body_constraint_ragdoll>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_ragdoll_first;
        head->m_partition_node.m_rbc_ragdoll_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_wheel>::T_internal_base *node = v50->m_list_rbc_wheel.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_wheel.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_wheel *rbc = &((phys_free_list<rigid_body_constraint_wheel>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_wheel_first;
        head->m_partition_node.m_rbc_wheel_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *node = v50->m_list_rbc_angular_actuator.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_angular_actuator.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_angular_actuator *rbc = &((phys_free_list<rigid_body_constraint_angular_actuator>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_angular_actuator_first;
        head->m_partition_node.m_rbc_angular_actuator_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_upright>::T_internal_base *node = v50->m_list_rbc_upright.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_upright.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_upright *rbc = &((phys_free_list<rigid_body_constraint_upright>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_upright_first;
        head->m_partition_node.m_rbc_upright_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *node = v50->m_list_rbc_custom_orientation.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_custom_orientation.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_custom_orientation *rbc = &((phys_free_list<rigid_body_constraint_custom_orientation>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_custom_orientation_first;
        head->m_partition_node.m_rbc_custom_orientation_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *node = v50->m_list_rbc_custom_path.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_custom_path.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_custom_path *rbc = &((phys_free_list<rigid_body_constraint_custom_path>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_custom_path_first;
        head->m_partition_node.m_rbc_custom_path_first = rbc;
    }
    for (phys_free_list<rigid_body_constraint_contact>::T_internal_base *node = v50->m_list_rbc_contact.m_dummy_head.m_next_T_internal;
        &v50->m_list_rbc_contact.m_dummy_head != node;
        node = node->m_next_T_internal)
    {
        rigid_body_constraint_contact *rbc = &((phys_free_list<rigid_body_constraint_contact>::T_internal *)node)->m_data;
        rigid_body *head = (rbc->b1 && rbc->b1->m_partition_node.m_partition_head) ? rbc->b1->m_partition_node.m_partition_head : nullptr;
        if (!head)
        {
            if ((!rbc->b2 || !rbc->b2->m_partition_node.m_partition_head)
                && _tlAssert("source/physics_system_internal.cpp", 229, "rbc.get_b2() && GIPN(rbc.get_b2())->m_partition_head", ""))
            {
                __debugbreak();
            }
            head = rbc->b2->m_partition_node.m_partition_head;
        }
        if (head->m_partition_node.m_partition_head != head
            && _tlAssert("source/physics_system_internal.cpp", 163, "GIPN(rb_partition_head)->m_partition_head == rb_partition_head", ""))
        {
            __debugbreak();
        }
        rbc->m_next = (rigid_body_constraint *)head->m_partition_node.m_rbc_contact_first;
        head->m_partition_node.m_rbc_contact_first = rbc;
    }
    if (transient_buffer->m_cur
        && _tlAssert("source/physics_system_internal.cpp", 300, "transient_buffer->is_empty()", ""))
    {
        __debugbreak();
    }
    m_list_island_count = i->m_list_island_count;
    if (m_list_island_count <= 0)
    {
        i->m_list_island = 0;
    }
    else
    {
        //i->m_list_island = (Ptr32<rigid_body> *)phys_transient_allocator::allocate(
        i->m_list_island = (Ptr32<rigid_body> *)transient_buffer->allocate(
            sizeof(rigid_body *) * m_list_island_count,
            sizeof(void *),
            0,
            "phys_transient_allocator out of memory.");
        v97 = i->m_list_rigid_body.m_dummy_head.m_next_T_internal;
        v98 = 0;
        for (; &i->m_list_rigid_body != (phys_free_list<rigid_body> *)v97; v97 = v97->m_next_T_internal)
        {
            v99 = (rigid_body *)&v97[2];
            if (v99->m_partition_node.m_partition_size > 0)
            {
                IPN_verify_rigid_bodies((rigid_body *)&v97[2]);
                if (v98 >= i->m_list_island_count
                    && _tlAssert(
                        "source/physics_system_internal.cpp",
                        314,
                        "list_island_cur < m_list_island_count",
                        ""))
                {
                    __debugbreak();
                }
                i->m_list_island[v98++] = v99;
            }
        }
        if (v98 != i->m_list_island_count)
        {
            if (_tlAssert(
                "source/physics_system_internal.cpp",
                319,
                "list_island_cur == m_list_island_count",
                ""))
            {
                __debugbreak();
            }
        }
        rigid_body_island_qsort(i->m_list_island, i->m_list_island_count);
    }
}

void __thiscall physics_system::time_step(float outside_delta_t, bool last_step)
{
    phys_free_list<rigid_body>::T_internal_base *m_next_T_internal; // edi
    phys_free_list<rigid_body> *i; // ebx
    phys_free_list<user_rigid_body>::T_internal_base *j; // edi
    void (*m_collision_callback)(void); // eax
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v8; // ebx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *m_prev_T_internal; // eax
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v10; // edx
    int v11; // ecx
    phys_free_list<rigid_body_constraint_contact>::T_internal *v12; // edi
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v13; // ecx
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *v14; // eax
    phys_free_list<user_rigid_body>::T_internal_base *v15; // edi
    phys_free_list<user_rigid_body> *p_m_list_user_rigid_body; // ebx
    int m_total_memory_allocated; // eax
    phys_transient_allocator::block_header *m_first_block; // eax
    char *m_cur; // ecx
    char *m_end; // edx
    void *m_slot_pool; // ebx
    unsigned int temp_buffer_12; // [esp+20h] [ebp-30h]
    volatile unsigned int temp_buffer_16; // [esp+24h] [ebp-2Ch]
    void *temp_buffer_20; // [esp+28h] [ebp-28h]
    int v26; // [esp+4Ch] [ebp-4h]
    int savedregs; // [esp+50h] [ebp+0h] BYREF

    m_next_T_internal = this->m_list_rigid_body.m_dummy_head.m_next_T_internal;
    this->m_flags |= 1u;
    this->m_outside_sub_delta_t = outside_delta_t;
    for ( i = &this->m_list_rigid_body;
                i != (phys_free_list<rigid_body> *)m_next_T_internal;
                m_next_T_internal = m_next_T_internal->m_next_T_internal )
    {
        rbint::collision_prolog((rigid_body *const)&m_next_T_internal[2], outside_delta_t);
    }
    for ( j = this->m_list_user_rigid_body.m_dummy_head.m_next_T_internal;
                &this->m_list_user_rigid_body != (phys_free_list<user_rigid_body> *)j;
                j = j->m_next_T_internal )
    {
        rbint::collision_prolog((user_rigid_body *)&j[2], outside_delta_t);
    }
    m_collision_callback = this->m_collision_callback;
    if ( m_collision_callback )
        m_collision_callback();
    v8 = this->m_list_rbc_contact.m_dummy_head.m_next_T_internal;
    this->m_flags &= ~1u;
    while ( &this->m_list_rbc_contact != (phys_free_list<rigid_body_constraint_contact> *)v8 )
    {
        m_prev_T_internal = v8[2].m_next_T_internal;
        v10 = v8 + 1;
        v11 = 0;
        if ( !m_prev_T_internal )
            goto LABEL_11;
        do
        {
            v11 += (int)bo1_raw32(m_prev_T_internal[4].m_prev_T_internal);
            m_prev_T_internal = m_prev_T_internal[6].m_prev_T_internal;
        }
        while ( m_prev_T_internal );
        if ( v11 )
        {
            v8 = v8->m_next_T_internal;
        }
        else
        {
LABEL_11:
            v8 = v8->m_next_T_internal;
            v12 = (phys_free_list<rigid_body_constraint_contact>::T_internal *)&v10[-1];
            PMM_VALIDATE((char *)&v10[-1], 0x38u, 4u);
            if ( !v12
                && _tlAssert("c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\phys_mem.h", 477, "data", "") )
            {
                __debugbreak();
            }
            --this->m_list_rbc_contact.m_list_count;
            //phys_free_list<rigid_body_constraint_contact>::debug_remove(&this->m_list_rbc_contact, v12);
            this->m_list_rbc_contact.debug_remove(v12);
            v13 = v12->m_prev_T_internal;
            v14 = v12->m_next_T_internal;
            v13->m_next_T_internal = v14;
            v14->m_prev_T_internal = v13;
            //rigid_body_constraint_contact::~rigid_body_constraint_contact(&v12->m_data);
            v12->m_data.~rigid_body_constraint_contact();
            PMM_FREE((unsigned __int8 *)v12, 0x38u, 4u);
        }
    }
    phys_transient_allocator transient_buffer; // [esp+2Ch] [ebp-24h] BYREF

    v26 = 0;
    physics_system::solver_priority_sort(&transient_buffer);
    physics_system::generate_partitions_and_stuff(&transient_buffer);
    if ( tlScratchpadLocked
        && _tlAssert(
                 "C:\\projects_pc\\cod\\codsrc\\tl\\base\\include\\tl_system.h",
                 215,
                 "!tlScratchpadLocked",
                 "Scratchpad is already locked!") )
    {
        __debugbreak();
    }
    tlScratchpadLocked = 1;
    constraint_solver_process(&transient_buffer, this, outside_delta_t);
    if ( !tlScratchpadLocked
        && _tlAssert(
                 "C:\\projects_pc\\cod\\codsrc\\tl\\base\\include\\tl_system.h",
                 221,
                 "tlScratchpadLocked",
                 "Scratchpad is already unlocked!") )
    {
        __debugbreak();
    }
    tlScratchpadLocked = 0;
    //phys_transient_allocator::reset(&transient_buffer);
    transient_buffer.reset();
    this->m_list_island = 0;
    this->m_list_island_count = 0;
    v15 = this->m_list_user_rigid_body.m_dummy_head.m_next_T_internal;
    p_m_list_user_rigid_body = &this->m_list_user_rigid_body;
    if ( last_step )
    {
        for ( ; p_m_list_user_rigid_body != (phys_free_list<user_rigid_body> *)v15; v15 = v15->m_next_T_internal )
            rbint::take_last_step((user_rigid_body *)&v15[2]);
    }
    else
    {
        for ( ; p_m_list_user_rigid_body != (phys_free_list<user_rigid_body> *)v15; v15 = v15->m_next_T_internal )
            rbint::take_next_step((user_rigid_body *)&v15[2], outside_delta_t);
    }
    m_total_memory_allocated = this->m_contact_point_buffer_1.m_total_memory_allocated;
    if ( this->m_contact_point_buffer_high_water > m_total_memory_allocated )
        m_total_memory_allocated = this->m_contact_point_buffer_high_water;
    this->m_contact_point_buffer_high_water = m_total_memory_allocated;
    //phys_transient_allocator::reset(&this->m_contact_point_buffer_2);
    this->m_contact_point_buffer_2.reset();
    m_first_block = this->m_contact_point_buffer_2.m_first_block;
    m_cur = this->m_contact_point_buffer_2.m_cur;
    m_end = this->m_contact_point_buffer_2.m_end;
    temp_buffer_12 = this->m_contact_point_buffer_2.m_total_memory_allocated;
    temp_buffer_16 = this->m_contact_point_buffer_2.m_mutex.m_count;
    temp_buffer_20 = this->m_contact_point_buffer_2.m_slot_pool;
    this->m_contact_point_buffer_2.m_first_block = this->m_contact_point_buffer_1.m_first_block;
    this->m_contact_point_buffer_2.m_cur = this->m_contact_point_buffer_1.m_cur;
    this->m_contact_point_buffer_2.m_end = this->m_contact_point_buffer_1.m_end;
    this->m_contact_point_buffer_2.m_total_memory_allocated = this->m_contact_point_buffer_1.m_total_memory_allocated;
    this->m_contact_point_buffer_2.m_mutex.m_count = this->m_contact_point_buffer_1.m_mutex.m_count;
    m_slot_pool = this->m_contact_point_buffer_1.m_slot_pool;
    this->m_contact_point_buffer_1.m_first_block = m_first_block;
    this->m_contact_point_buffer_1.m_cur = m_cur;
    this->m_contact_point_buffer_1.m_end = m_end;
    this->m_contact_point_buffer_1.m_total_memory_allocated = temp_buffer_12;
    this->m_contact_point_buffer_1.m_mutex.m_count = temp_buffer_16;
    this->m_contact_point_buffer_2.m_slot_pool = m_slot_pool;
    this->m_contact_point_buffer_1.m_slot_pool = temp_buffer_20;
    if ( m_first_block
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\phys_transient_allocator.h",
                 69,
                 "m_first_block == NULL",
                 "") )
    {
        __debugbreak();
    }
    v26 = -1;
    if ( transient_buffer.m_first_block )
    {
        if ( _tlAssert(
                     "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\phys_transient_allocator.h",
                     69,
                     "m_first_block == NULL",
                     "") )
        {
            __debugbreak();
        }
    }
}

void __thiscall physics_system::frame_advance(float delta_t)
{
    phys_free_list<user_rigid_body>::T_internal_base *i; // edi
    phys_free_list<rigid_body_constraint_point>::T_internal_base *j; // eax
    phys_free_list<rigid_body_constraint_hinge>::T_internal_base *k; // eax
    phys_free_list<rigid_body_constraint_distance>::T_internal_base *m; // edi
    phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *n; // eax
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *ii; // eax
    phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *jj; // edi
    phys_free_list<rigid_body_constraint_upright>::T_internal_base *kk; // eax
    phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *mm; // eax
    phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *nn; // eax
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *m_next_T_internal; // eax
    phys_free_list<rigid_body_constraint_contact> *i1; // edx
    int v15; // eax
    int v16; // edi
    phys_free_list<rigid_body_constraint_point>::T_internal_base *i2; // eax
    phys_free_list<rigid_body_constraint_hinge>::T_internal_base *i3; // eax
    phys_free_list<rigid_body_constraint_distance>::T_internal_base *v19; // edi
    phys_free_list<rigid_body_constraint_ragdoll>::T_internal_base *i4; // eax
    phys_free_list<rigid_body_constraint_wheel>::T_internal_base *i5; // eax
    phys_free_list<rigid_body_constraint_angular_actuator>::T_internal_base *v22; // edi
    phys_free_list<rigid_body_constraint_upright>::T_internal_base *i6; // eax
    phys_free_list<rigid_body_constraint_custom_orientation>::T_internal_base *i7; // eax
    phys_free_list<rigid_body_constraint_custom_path>::T_internal_base *i8; // eax
    phys_free_list<rigid_body_constraint_contact>::T_internal_base *i9; // esi
    float v27; // [esp+14h] [ebp-Ch]
    float outside_delta_t; // [esp+14h] [ebp-Ch]
    float v29; // [esp+18h] [ebp-8h]
    float v30; // [esp+18h] [ebp-8h]
    int sub_count; // [esp+1Ch] [ebp-4h]
    int vars0; // [esp+20h] [ebp+0h] BYREF

    phys_assert_info_frame_advance_all();
    sub_count = (int)(delta_t / this->m_max_delta_t);
    v29 = (double)sub_count * this->m_max_delta_t;
    if (v29 < (double)delta_t)
        ++sub_count;
    v30 = (float)sub_count;
    v27 = v30 * this->m_max_delta_t;
    if (v27 < (double)delta_t
        && _tlAssert("source/physics_system_internal.cpp", 367, "delta_t <= m_max_delta_t * sub_count", ""))
    {
        __debugbreak();
    }
    for (i = this->m_list_user_rigid_body.m_dummy_head.m_next_T_internal;
        &this->m_list_user_rigid_body != (phys_free_list<user_rigid_body> *)i;
        i = i->m_next_T_internal)
    {
        rbint::prolog_frame_advance((user_rigid_body *)&i[2], delta_t);
    }
    for (j = this->m_list_rbc_point.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_point != (phys_free_list<rigid_body_constraint_point> *)j;
        j = j->m_next_T_internal)
    {
        ;
    }
    for (k = this->m_list_rbc_hinge.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_hinge != (phys_free_list<rigid_body_constraint_hinge> *)k;
        k = k->m_next_T_internal)
    {
        ;
    }
    for (m = this->m_list_rbc_dist.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_dist != (phys_free_list<rigid_body_constraint_distance> *)m;
        m = m->m_next_T_internal)
    {
        //rigid_body_constraint_distance::outer_prolog_update((rigid_body_constraint_distance *)&m[2], delta_t);
        ((rigid_body_constraint_distance *)&m[2])->outer_prolog_update(delta_t);
    }
    for (n = this->m_list_rbc_ragdoll.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_ragdoll != (phys_free_list<rigid_body_constraint_ragdoll> *)n;
        n = n->m_next_T_internal)
    {
        ;
    }
    for (ii = this->m_list_rbc_wheel.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_wheel != (phys_free_list<rigid_body_constraint_wheel> *)ii;
        ii = ii->m_next_T_internal)
    {
        ;
    }
    for (jj = this->m_list_rbc_angular_actuator.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_angular_actuator != (phys_free_list<rigid_body_constraint_angular_actuator> *)jj;
        jj = jj->m_next_T_internal)
    {
        //rigid_body_constraint_angular_actuator::outer_prolog_update(
        //    (rigid_body_constraint_angular_actuator *)&jj[2],
        //    COERCE_FLOAT(&vars0),
        //    delta_t);
        ((rigid_body_constraint_angular_actuator *)&jj[2])->outer_prolog_update(delta_t);
    }
    for (kk = this->m_list_rbc_upright.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_upright != (phys_free_list<rigid_body_constraint_upright> *)kk;
        kk = kk->m_next_T_internal)
    {
        ;
    }
    for (mm = this->m_list_rbc_custom_orientation.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_custom_orientation != (phys_free_list<rigid_body_constraint_custom_orientation> *)mm;
        mm = mm->m_next_T_internal)
    {
        ;
    }
    for (nn = this->m_list_rbc_custom_path.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_custom_path != (phys_free_list<rigid_body_constraint_custom_path> *)nn;
        nn = nn->m_next_T_internal)
    {
        ;
    }
    m_next_T_internal = this->m_list_rbc_contact.m_dummy_head.m_next_T_internal;
    for (i1 = &this->m_list_rbc_contact;
        i1 != (phys_free_list<rigid_body_constraint_contact> *)m_next_T_internal;
        m_next_T_internal = m_next_T_internal->m_next_T_internal)
    {
        ;
    }
    v15 = 0;
    if (sub_count > 0)
    {
        do
        {
            v16 = v15 + 1;
            outside_delta_t = delta_t / v30;
            physics_system::time_step(outside_delta_t, v15 + 1 == sub_count);
            v15 = v16;
        } while (v16 < sub_count);
        i1 = &this->m_list_rbc_contact;
    }
    for (i2 = this->m_list_rbc_point.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_point != (phys_free_list<rigid_body_constraint_point> *)i2;
        i2 = i2->m_next_T_internal)
    {
        ;
    }
    for (i3 = this->m_list_rbc_hinge.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_hinge != (phys_free_list<rigid_body_constraint_hinge> *)i3;
        i3 = i3->m_next_T_internal)
    {
        ;
    }
    v19 = this->m_list_rbc_dist.m_dummy_head.m_next_T_internal;
    if (&this->m_list_rbc_dist != (phys_free_list<rigid_body_constraint_distance> *)v19)
    {
        do
        {
            //rigid_body_constraint_distance::outer_epilog_update((rigid_body_constraint_distance *)&v19[2], delta_t);
            ((rigid_body_constraint_distance *)&v19[2])->outer_epilog_update(delta_t);
            v19 = v19->m_next_T_internal;
        } while (&this->m_list_rbc_dist != (phys_free_list<rigid_body_constraint_distance> *)v19);
        i1 = &this->m_list_rbc_contact;
    }
    for (i4 = this->m_list_rbc_ragdoll.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_ragdoll != (phys_free_list<rigid_body_constraint_ragdoll> *)i4;
        i4 = i4->m_next_T_internal)
    {
        ;
    }
    for (i5 = this->m_list_rbc_wheel.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_wheel != (phys_free_list<rigid_body_constraint_wheel> *)i5;
        i5 = i5->m_next_T_internal)
    {
        ;
    }
    v22 = this->m_list_rbc_angular_actuator.m_dummy_head.m_next_T_internal;
    if (&this->m_list_rbc_angular_actuator != (phys_free_list<rigid_body_constraint_angular_actuator> *)v22)
    {
        do
        {
            //rigid_body_constraint_angular_actuator::outer_epilog_update((rigid_body_constraint_angular_actuator *)&v22[2], delta_t);
            ((rigid_body_constraint_angular_actuator *)&v22[2])->outer_epilog_update(delta_t);
            v22 = v22->m_next_T_internal;
        } while (&this->m_list_rbc_angular_actuator != (phys_free_list<rigid_body_constraint_angular_actuator> *)v22);
        i1 = &this->m_list_rbc_contact;
    }
    for (i6 = this->m_list_rbc_upright.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_upright != (phys_free_list<rigid_body_constraint_upright> *)i6;
        i6 = i6->m_next_T_internal)
    {
        ;
    }
    for (i7 = this->m_list_rbc_custom_orientation.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_custom_orientation != (phys_free_list<rigid_body_constraint_custom_orientation> *)i7;
        i7 = i7->m_next_T_internal)
    {
        ;
    }
    for (i8 = this->m_list_rbc_custom_path.m_dummy_head.m_next_T_internal;
        &this->m_list_rbc_custom_path != (phys_free_list<rigid_body_constraint_custom_path> *)i8;
        i8 = i8->m_next_T_internal)
    {
        ;
    }
    for (i9 = this->m_list_rbc_contact.m_dummy_head.m_next_T_internal;
        i1 != (phys_free_list<rigid_body_constraint_contact> *)i9;
        i9 = i9->m_next_T_internal)
    {
        ;
    }
}

physics_system *__cdecl physics_system::create_physics_system()
{
    physics_system *v0; // eax

    v0 = (physics_system *)PMM_PERM_ALLOCATE(sizeof(physics_system), 16);
    if (v0)
    {
        //return physics_system::physics_system(v0);
        return new (v0) physics_system;
    }
    else
        return 0;
}

void __cdecl physics_system::initialize()
{
    g_physics_system = physics_system::create_physics_system();
}

void __cdecl physics_system::destroy_physics_system(physics_system *psys)
{
    //physics_system::~physics_system(psys);
    psys->~physics_system();
}

void __cdecl physics_system::shutdown()
{
    //physics_system::~physics_system(g_physics_system);
    g_physics_system->~physics_system();
    g_physics_system = 0;
}

void __cdecl IPN_partition_process(const rigid_body_constraint *rbc, int *island_count)
{
    rigid_body *b2; // ecx
    rigid_body *m_partition_head; // esi
    rigid_body *v4; // edi

    b2 = rbc->b2;
    if ( rbc->b1 )
    {
        if ( b2 )
        {
            m_partition_head = rbc->b1->m_partition_node.m_partition_head;
            v4 = b2->m_partition_node.m_partition_head;
            if ( m_partition_head )
            {
                if ( v4 && m_partition_head != v4 )
                {
                    if ( --*island_count <= 0
                        && _tlAssert("source/physics_system_internal.cpp", 215, "*island_count > 0", "") )
                    {
                        __debugbreak();
                    }
                    if ( m_partition_head->m_partition_node.m_partition_size < v4->m_partition_node.m_partition_size )
                        IPN_merge(v4, m_partition_head);
                    else
                        IPN_merge(m_partition_head, v4);
                }
            }
        }
    }
}

void __cdecl SetIdentity(phys_mat44 *m)
{
    m->x.x = PHYS_IDENTITY_MATRIX.x.x;
    m->x.y = PHYS_IDENTITY_MATRIX.x.y;
    m->x.z = PHYS_IDENTITY_MATRIX.x.z;
    m->y.x = PHYS_IDENTITY_MATRIX.y.x;
    m->y.y = PHYS_IDENTITY_MATRIX.y.y;
    m->y.z = PHYS_IDENTITY_MATRIX.y.z;
    m->z.x = PHYS_IDENTITY_MATRIX.z.x;
    m->z.y = PHYS_IDENTITY_MATRIX.z.y;
    m->z.z = PHYS_IDENTITY_MATRIX.z.z;
    m->w.x = PHYS_IDENTITY_MATRIX.w.x;
    m->w.y = PHYS_IDENTITY_MATRIX.w.y;
    m->w.z = PHYS_IDENTITY_MATRIX.w.z;
}

void rigid_body::swap_last_position()
{
    float x; // eax
    double v3; // st7
    float y; // ecx
    float z; // edx
    double v6; // st7
    float v7; // [esp+10h] [ebp-10h]
    float v8; // [esp+10h] [ebp-10h]
    float v9; // [esp+10h] [ebp-10h]
    float v10; // [esp+10h] [ebp-10h]
    float v11; // [esp+10h] [ebp-10h]
    float v12; // [esp+10h] [ebp-10h]

    x = this->m_last_position.x;
    v3 = this->m_mat.w.x;
    y = this->m_last_position.y;
    z = this->m_last_position.z;
    this->m_last_position.x = v3;
    this->m_last_position.y = this->m_mat.w.y;
    this->m_last_position.z = this->m_mat.w.z;
    this->m_mat.w.x = x;
    this->m_mat.w.y = y;
    this->m_mat.w.z = z;
    v6 = 100000.0;
    v7 = fabs(this->m_last_position.x);
    if ( v7 > 100000.0
        || (v8 = fabs(this->m_last_position.y), v8 > 100000.0)
        || (v9 = fabs(this->m_last_position.z), v9 > 100000.0) )
    {
        phys_exec_debug_callback(this);
        v6 = 100000.0;
    }
    v10 = fabs(this->m_mat.w.x);
    if ( v10 > v6 || (v11 = fabs(this->m_mat.w.y), v11 > v6) || (v12 = fabs(this->m_mat.w.z), v6 < v12) )
        phys_exec_debug_callback(this);
}

void __cdecl rbint::prolog_frame_advance(user_rigid_body *rb, float delta_t)
{
    double v3; // st7
    int savedregs; // [esp+18h] [ebp+0h] BYREF
    float rba; // [esp+20h] [ebp+8h]
    float rbb; // [esp+20h] [ebp+8h]
    float rbc; // [esp+20h] [ebp+8h]
    float rbd; // [esp+20h] [ebp+8h]
    float rbe; // [esp+20h] [ebp+8h]
    float rbf; // [esp+20h] [ebp+8h]

    if ( (rb->m_flags & 0x20) == 0
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 37,
                 "rb->is_user_rigid_body()",
                 "") )
    {
        __debugbreak();
    }
    if ( !rb->m_dictator
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 38,
                 "rb->m_dictator",
                 "") )
    {
        __debugbreak();
    }
    nuge::calc_velocities(&rb->m_mat, rb->m_dictator, delta_t, &rb->m_t_vel, &rb->m_a_vel);
    v3 = 100000.0;
    rba = fabs(rb->m_t_vel.x);
    if ( rba > 100000.0 || (rbb = fabs(rb->m_t_vel.y), rbb > 100000.0) || (rbc = fabs(rb->m_t_vel.z), rbc > 100000.0) )
    {
        phys_exec_debug_callback(rb);
        v3 = 100000.0;
    }
    rbd = fabs(rb->m_a_vel.x);
    if ( rbd > v3 || (rbe = fabs(rb->m_a_vel.y), rbe > v3) || (rbf = fabs(rb->m_a_vel.z), v3 < rbf) )
        phys_exec_debug_callback(rb);
}

void __cdecl rbint::collision_prolog(user_rigid_body *rb, float delta_t)
{
    float v2; // [esp-20h] [ebp-2Ch]
    float v3; // [esp-1Ch] [ebp-28h]
    float v4; // [esp-18h] [ebp-24h]
    float v5; // [esp-4h] [ebp-10h]
    float v6; // [esp-4h] [ebp-10h]
    float v7; // [esp-4h] [ebp-10h]

    if ( (rb->m_flags & 0x20) == 0
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 46,
                 "rb->is_user_rigid_body()",
                 "") )
    {
        __debugbreak();
    }
    if ( !rb->m_dictator
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 47,
                 "rb->m_dictator",
                 "") )
    {
        __debugbreak();
    }
    v2 = rb->m_t_vel.x * delta_t;
    v3 = rb->m_t_vel.y * delta_t;
    v4 = delta_t * rb->m_t_vel.z;
    rb->m_moved_vec.x = v2;
    rb->m_moved_vec.y = v3;
    rb->m_moved_vec.z = v4;
    v5 = fabs(rb->m_moved_vec.x);
    if ( v5 > 100000.0 || (v6 = fabs(rb->m_moved_vec.y), v6 > 100000.0) || (v7 = fabs(rb->m_moved_vec.z), v7 > 100000.0) )
        phys_exec_debug_callback(rb);
    rb->m_smallest_lambda = 0.0;
}

void rbint::take_next_step(user_rigid_body *rb, float delta_t)
{
    _BYTE v3[12]; // [esp+18h] [ebp-5Ch] BYREF
    phys_mat44 rv; // [esp+24h] [ebp-50h]
    //unsigned int v5[3]; // [esp+68h] [ebp-Ch] BYREF
    //_UNKNOWN *retaddr; // [esp+74h] [ebp+0h]
    //
    //v5[0] = a1;
    //v5[1] = retaddr;
    if ( (rb->m_flags & 0x20) == 0
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 65,
                 "rb->is_user_rigid_body()",
                 "") )
    {
        __debugbreak();
    }
    if ( !rb->m_dictator
        && _tlAssert(
                 "c:\\projects_pc\\cod\\codsrc\\tl\\physics\\include\\rigid_body_internal.h",
                 66,
                 "rb->m_dictator",
                 "") )
    {
        __debugbreak();
    }
    rv.w.y = rb->m_t_vel.x * delta_t;
    rv.w.z = rb->m_t_vel.y * delta_t;
    rv.w.w = rb->m_t_vel.z * delta_t;
    rb->m_mat.w.x = rb->m_mat.w.x + rv.w.y;
    rb->m_mat.w.y = rb->m_mat.w.y + rv.w.z;
    rb->m_mat.w.z = rv.w.w + rb->m_mat.w.z;
    make_rotate((phys_mat44 *)v3, &rb->m_a_vel, delta_t, 1000.0);
    phys_multiply_mat(&rb->m_mat, (const phys_mat44 *)v3, &rb->m_mat);
}

void __cdecl rbint::collision_prolog(rigid_body *const rb, float delta_t)
{
    float v2; // [esp-30h] [ebp-3Ch]
    float v3; // [esp-2Ch] [ebp-38h]
    float v4; // [esp-28h] [ebp-34h]
    float v5; // [esp-20h] [ebp-2Ch]
    float v6; // [esp-20h] [ebp-2Ch]
    float v7; // [esp-1Ch] [ebp-28h]
    float v8; // [esp-1Ch] [ebp-28h]
    float v9; // [esp-18h] [ebp-24h]
    float v10; // [esp-18h] [ebp-24h]
    float v11; // [esp-4h] [ebp-10h]
    float v12; // [esp-4h] [ebp-10h]
    float v13; // [esp-4h] [ebp-10h]

    v5 = rb->m_t_vel.x * delta_t;
    v7 = rb->m_t_vel.y * delta_t;
    v9 = delta_t * rb->m_t_vel.z;
    v2 = v5 + rb->m_mat.w.x;
    v3 = rb->m_mat.w.y + v7;
    v4 = rb->m_mat.w.z + v9;
    v6 = v2 - rb->m_last_position.x;
    v8 = v3 - rb->m_last_position.y;
    v10 = v4 - rb->m_last_position.z;
    rb->m_moved_vec.x = v6;
    rb->m_moved_vec.y = v8;
    rb->m_moved_vec.z = v10;
    v11 = fabs(rb->m_moved_vec.x);
    if ( v11 > 100000.0
        || (v12 = fabs(rb->m_moved_vec.y), v12 > 100000.0)
        || (v13 = fabs(rb->m_moved_vec.z), v13 > 100000.0) )
    {
        phys_exec_debug_callback(rb);
    }
    rb->m_smallest_lambda = 1.0;
    //rigid_body::swap_last_position(rb);
    rb->swap_last_position();
    rb->m_largest_vel_sq = 0.0;
}

void physics_system::validate_member(environment_rigid_body *rb)
{
    unsigned int m_flags; // edx

    if ( rb )
    {
        m_flags = rb->m_flags;
        if ( (m_flags & 0x10) != 0 )
        {
            iassert(rb == &m_environment_rigid_body);
        }
        else
        {
            //p_m_partition_head = (char *)&rb[-1].m_partition_node.m_partition_head;
            if ((m_flags & 0x20) != 0)
            {
                using TI = phys_free_list<user_rigid_body>::T_internal;
#if !BO1_PTR32
                static_assert(sizeof(TI) == 0x1D0, "size mismatch");
#endif
                TI *ti = (TI *)((char *)rb - offsetof(TI, m_data));
                PMM_VALIDATE((char *)ti, sizeof(TI), 16);

                //PMM_VALIDATE(p_m_partition_head, 0x1D0u, 0x10u);
            }
            else
            {
                using TI = phys_free_list<rigid_body>::T_internal;
#if !BO1_PTR32
                static_assert(sizeof(TI) == 0x180, "size mismatch");
#endif
                TI *ti = (TI *)((char *)rb - offsetof(TI, m_data));
                PMM_VALIDATE((char *)ti, sizeof(TI), 16);

                //PMM_VALIDATE(p_m_partition_head, 0x180u, 0x10u);
            }
        }
    }
}

void physics_system::solver_priority_sort(phys_transient_allocator *transient_buffer)
{
    rigid_body_constraint_contact **v3; // edi

    if ( this->m_list_rbc_contact.m_list_count >= 4 )
    {
        if ( transient_buffer->m_cur )
        {
            if ( _tlAssert("source/physics_system_internal.cpp", 351, "transient_buffer->is_empty()", "") )
                __debugbreak();
        }
        //v3 = (rigid_body_constraint_contact **)phys_transient_allocator::allocate(
        //                                                                                 transient_buffer,
        //                                                                                 4 * this->m_list_rbc_contact.m_list_count,
        //                                                                                 4,
        //                                                                                 0,
        //                                                                                 "phys_transient_allocator out of memory.");
        v3 = (rigid_body_constraint_contact **)transient_buffer->allocate((int)sizeof(rigid_body_constraint_contact *) * this->m_list_rbc_contact.m_list_count, 8, 0, "phs_Transient_allocator out of memory.");
        //phys_free_list<rigid_body_constraint_contact>::ptr_array_read(
        //    &this->m_list_rbc_contact,
        //    v3,
        //    this->m_list_rbc_contact.m_list_count);
        this->m_list_rbc_contact.ptr_array_read(v3, this->m_list_rbc_contact.m_list_count);
        merge_sort(v3, this->m_list_rbc_contact.m_list_count);
        //phys_free_list<rigid_body_constraint_contact>::ptr_array_write(
        //    &this->m_list_rbc_contact,
        //    v3,
        //    this->m_list_rbc_contact.m_list_count);
        this->m_list_rbc_contact.ptr_array_write(v3, this->m_list_rbc_contact.m_list_count);
        //phys_transient_allocator::reset(transient_buffer);
        transient_buffer->reset();
    }
}