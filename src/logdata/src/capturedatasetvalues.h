// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// F01h1 private helper of capturedatasetadapter.cpp: converts one captured text to its typed
// value. Not installed and not part of any public contract.
#include "capturedatasetadapter.h"

// The value parseTypedValue gives for the column type. Text it refuses (invalid_utf16,
// value_limit) and values whose JSON could exceed MaxValueJsonBytes (value_limit) become Invalid
// with the reason and a publishable lexeme: unpaired surrogates as U+FFFD, cut, never inside a
// surrogate pair, to MaxTextUnits units and to the value's JSON byte share. String values drop
// their duplicate lexeme.
DataResult<FieldValue> convertCaptureText( const QString& text, const CaptureColumnSpec& column );
