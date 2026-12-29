#pragma once

//
// NET SMOOTH: DRAW CARS RUNNING ON THROUGH A CLIENT HOLD
//
// When a client's simulation holds (no host frame to apply), the picture runs ahead of it
// (client_extrapolate.h keeps the lead). Each car is drawn where its last step's motion and
// turn would take it in that many frames, and the local player's camera moves with their car.
// After a burst the picture may instead run up to a frame behind: each car is drawn back along
// that same last step, a position the simulation already had.
// Only what gets drawn changes: each node's transform matrix and the camera placement are
// offset just before the scene is drawn and put back right after, so the simulation, its
// collision boxes and its random draws never see the guess.
//
// Everything else (scenery, particles, other objects) holds as before. A car that jumped
// further in one step than any car can drive (a respawn) isn't extrapolated.
//

void	NetSmooth_ResetRace(void);
void	NetSmooth_RecordStep(void);			// after each applied host frame
void	NetSmooth_BeginDraw(void);			// just before the race's scene is drawn
void	NetSmooth_EndDraw(void);			// right after
