#include "B2LSecTsParser.h"

#define SEC_TS_COORDINATE_EVENT          0
#define SEC_TS_COORDINATE_ACTION_PRESS   1
#define SEC_TS_COORDINATE_ACTION_MOVE    2
#define SEC_TS_COORDINATE_ACTION_RELEASE 3

#define SEC_TS_TOUCHTYPE_NORMAL  0
#define SEC_TS_TOUCHTYPE_GLOVE   3
#define SEC_TS_TOUCHTYPE_STYLUS  4
#define SEC_TS_TOUCHTYPE_PALM    5
#define SEC_TS_TOUCHTYPE_WET     6

/*
 * The controller's own guess at what touches it. Round 141: a finger it takes
 * for a palm or for a wet one is a finger too, as it is for Android on this
 * phone; its press was dropped, and with it the whole touch.
 */
static int
IsPointerTouchType (
  B2L_U8  TouchType
  )
{
  return (TouchType == SEC_TS_TOUCHTYPE_NORMAL) ||
         (TouchType == SEC_TS_TOUCHTYPE_GLOVE)  ||
         (TouchType == SEC_TS_TOUCHTYPE_STYLUS) ||
         (TouchType == SEC_TS_TOUCHTYPE_PALM)   ||
         (TouchType == SEC_TS_TOUCHTYPE_WET);
}

B2L_SEC_TS_PARSE_RESULT
B2LSecTsParseEvent (
  const B2L_U8         Event[B2L_SEC_TS_EVENT_SIZE],
  B2L_SEC_TS_POINTER  *Pointer
  )
{
  B2L_U8   Action;
  B2L_U8   EventId;
  B2L_U8   Pressure;
  B2L_U8   TouchId;
  B2L_U8   TouchType;
  B2L_U16  X;
  B2L_U16  Y;

  if ((Event == 0) || (Pointer == 0)) {
    return B2LSecTsInvalid;
  }

  EventId = Event[0] & 0x03;
  if (EventId != SEC_TS_COORDINATE_EVENT) {
    return B2LSecTsIgnored;
  }

  Action    = (Event[0] >> 6) & 0x03;
  TouchId   = (Event[0] >> 2) & 0x0F;
  TouchType = (B2L_U8)(((Event[6] >> 6) << 2) | (Event[7] >> 6));

  if ((TouchId == 0) || (Action == 0)) {
    return B2LSecTsInvalid;
  }

  X        = (B2L_U16)(((B2L_U16)Event[1] << 4) | (Event[3] >> 4));
  Y        = (B2L_U16)(((B2L_U16)Event[2] << 4) | (Event[3] & 0x0F));
  Pressure = Event[6] & 0x3F;

  if (Action == SEC_TS_COORDINATE_ACTION_PRESS) {
    if (Pointer->Active || !IsPointerTouchType (TouchType)) {
      return B2LSecTsIgnored;
    }

    Pointer->Active   = 1;
    Pointer->TouchId  = TouchId;
    Pointer->X        = X;
    Pointer->Y        = Y;
    Pointer->Pressure = (Pressure == 0) ? 1 : Pressure;
    return B2LSecTsUpdated;
  }

  if (!Pointer->Active || (TouchId != Pointer->TouchId)) {
    return B2LSecTsIgnored;
  }

  if (Action == SEC_TS_COORDINATE_ACTION_RELEASE) {
    Pointer->Active   = 0;
    Pointer->TouchId  = 0;
    Pointer->X        = X;
    Pointer->Y        = Y;
    Pointer->Pressure = 0;
    return B2LSecTsUpdated;
  }

  if ((Action == SEC_TS_COORDINATE_ACTION_MOVE) &&
      IsPointerTouchType (TouchType)) {
    Pointer->X        = X;
    Pointer->Y        = Y;
    Pointer->Pressure = (Pressure == 0) ? 1 : Pressure;
    return B2LSecTsUpdated;
  }

  return B2LSecTsIgnored;
}

B2L_U8
B2LSecTsRemainingEvents (
  const B2L_U8  Event[B2L_SEC_TS_EVENT_SIZE]
  )
{
  if (Event == 0) {
    return 0;
  }

  /*
   * Five bits. The sixth says that this touch is the strongest one, and two
   * more hold a part of its type: read as part of the count it was 32 events
   * more than there were, and 31 empty places were fetched, 7 ms of the bus,
   * at every press and release (boots 143 and 145).
   */
  return Event[7] & 0x1F;
}

B2L_SEC_TS_PARSE_RESULT
B2LSecTsParseTouch (
  const B2L_U8         Event[B2L_SEC_TS_EVENT_SIZE],
  B2L_SEC_TS_TOUCHES  *Touches,
  unsigned            *Finger
  )
{
  B2L_U8               Action;
  B2L_U8               TouchId;
  B2L_SEC_TS_POINTER  *Pointer;

  if ((Event == 0) || (Touches == 0) || (Finger == 0)) {
    return B2LSecTsInvalid;
  }

  if ((Event[0] & 0x03) != SEC_TS_COORDINATE_EVENT) {
    return B2LSecTsIgnored;
  }

  Action  = (Event[0] >> 6) & 0x03;
  TouchId = (Event[0] >> 2) & 0x0F;
  if ((TouchId == 0) || (Action == 0)) {
    return B2LSecTsInvalid;
  }

  if (TouchId > B2L_SEC_TS_FINGERS) {
    return B2LSecTsIgnored;
  }

  /*
   * The one-pointer parser does the rest: with a pointer that is not down it
   * takes this touch's press, and with one that is down it takes only the
   * events of the number it holds, which is this one.
   */
  Pointer = &Touches->Finger[TouchId - 1];
  if (!Pointer->Active && (Action == SEC_TS_COORDINATE_ACTION_MOVE)) {
    /*
     * Round 171: a finger that moves is on the glass, whatever became of its
     * press (lost, or from before the display was lit): taken as one, as the
     * stock driver does.
     */
    B2L_U8    Press[B2L_SEC_TS_EVENT_SIZE];
    unsigned  Index;

    for (Index = 0; Index < B2L_SEC_TS_EVENT_SIZE; Index++) {
      Press[Index] = Event[Index];
    }

    Press[0] = (B2L_U8)((Event[0] & 0x3F) | (SEC_TS_COORDINATE_ACTION_PRESS << 6));
    if (B2LSecTsParseEvent (Press, Pointer) != B2LSecTsUpdated) {
      return B2LSecTsIgnored;
    }
  } else if (B2LSecTsParseEvent (Event, Pointer) != B2LSecTsUpdated) {
    return B2LSecTsIgnored;
  }

  *Finger = (unsigned)TouchId - 1;
  return B2LSecTsUpdated;
}

unsigned
B2LSecTsTouchesDown (
  const B2L_SEC_TS_TOUCHES  *Touches
  )
{
  unsigned  Down;
  unsigned  Index;

  if (Touches == 0) {
    return 0;
  }

  Down = 0;
  for (Index = 0; Index < B2L_SEC_TS_FINGERS; Index++) {
    Down += Touches->Finger[Index].Active ? 1u : 0u;
  }

  return Down;
}
