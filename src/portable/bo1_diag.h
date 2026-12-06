#pragma once
// BOZportable: opt-in bring-up logging. +set bo1_splitdiag 1 turns the splitscreen diagnostics back on
// (per-packet, per-view and per-player lines and the frame heartbeat); they are off by default.
#include <universal/dvar.h>
#include <cstdlib>

inline bool BO1_SplitDiag()
{
    static const dvar_s *s_dvar;
    if ( !s_dvar )
        s_dvar = Dvar_FindVar("bo1_splitdiag");
    if ( !s_dvar )
        return false;
    if ( s_dvar->type == DVAR_TYPE_STRING )
        return s_dvar->current.string && std::atoi(s_dvar->current.string) != 0;
    return s_dvar->current.enabled;
}

// A dvar that may have been created by "+set" on the command line (then it is a string dvar until something
// registers it): true for a non-zero value of any type.
inline bool BO1_DvarOn(const char *name)
{
    const dvar_s *d = Dvar_FindVar(name);
    if ( !d )
        return false;
    if ( d->type == DVAR_TYPE_STRING )
        return d->current.string && std::atoi(d->current.string) != 0;
    if ( d->type == DVAR_TYPE_INT )
        return d->current.integer != 0;
    return d->current.enabled;
}
