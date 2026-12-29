#include "game.h"
#include "net_smooth.h"
#include "client_extrapolate.h"

#include <math.h>
#include <string.h>

#define MAX_SMOOTH_NODES	(MAX_PLAYERS * 16)	// a car, its wheels and head, and their shadows
#define MAX_SPEED			200.0f				// units a tick; faster is a respawn, not driving
#define MAX_TURN_PER_TICK	0.2f				// radians; more is a spin we won't guess at

typedef struct
{
	OGLPoint3D	pos[2];							// the car after its last two steps
	float		rotY[2];
	float		ticks;							// how long the last step was: 1 normally, more after a host stall
	int			count;
} CarHistory;

static CarHistory			gHistory[MAX_PLAYERS];
static struct { ObjNode *node; OGLMatrix4x4 matrix; } gSaved[MAX_SMOOTH_NODES];
static int					gNumSaved;
static OGLCameraPlacement	gSavedCamera;
static Boolean				gCameraSaved;


static Boolean IsLiveNode(const ObjNode *node)
{
	return node && node->CType != INVALID_NODE_FLAG;
}


void NetSmooth_ResetRace(void)
{
	memset(gHistory, 0, sizeof(gHistory));
	gNumSaved = 0;
	gCameraSaved = false;
}


void NetSmooth_RecordStep(void)
{
	for (int i = 0; i < gNumTotalPlayers && i < MAX_PLAYERS; i++)
	{
		CarHistory *h = &gHistory[i];
		const ObjNode *car = gPlayerInfo[i].objNode;
		if (!IsLiveNode(car))
		{
			h->count = 0;
			continue;
		}
		h->pos[0] = h->pos[1];
		h->rotY[0] = h->rotY[1];
		h->pos[1] = car->Coord;
		h->rotY[1] = car->Rot.y;
		h->ticks = ClientExtrap_StepTicks(gFramesPerSecondFrac, gTargetFPS);
		if (h->count < 2)
			h->count++;
	}
}


static void OffsetNode(ObjNode *node, const OGLMatrix4x4 *world)
{
	if (!IsLiveNode(node) || gNumSaved >= MAX_SMOOTH_NODES)
		return;
	gSaved[gNumSaved].node = node;
	gSaved[gNumSaved].matrix = node->BaseTransformMatrix;
	gNumSaved++;

	OGLMatrix4x4 moved;
	OGLMatrix4x4_Multiply(&node->BaseTransformMatrix, world, &moved);	// the node's transform, then the world move
	node->BaseTransformMatrix = moved;
	SetObjectTransformMatrix(node);
}


void NetSmooth_BeginDraw(void)
{
	gNumSaved = 0;
	gCameraSaved = false;

	const float lead = GetClientExtrapolationLead();
	if (lead == 0.0f || !gIsNetworkClient || !gNetGameInProgress)
		return;

	for (int i = 0; i < gNumTotalPlayers && i < MAX_PLAYERS; i++)
	{
		const CarHistory *h = &gHistory[i];
		ObjNode *car = gPlayerInfo[i].objNode;
		if (h->count < 2 || !IsLiveNode(car))
			continue;

				/* THE LAST STEP'S VELOCITY AND TURN RATE, PER TICK, RUN ON FOR `lead` TICKS */
				/* (BACK ALONG IT WHEN THE PICTURE IS BEHIND)							*/

		const float per = 1.0f / h->ticks;
		const OGLVector3D step = { (h->pos[1].x - h->pos[0].x) * per, (h->pos[1].y - h->pos[0].y) * per,
								   (h->pos[1].z - h->pos[0].z) * per };
		if (sqrtf(step.x * step.x + step.y * step.y + step.z * step.z) > MAX_SPEED)
			continue;
		float turn = remainderf(h->rotY[1] - h->rotY[0], 2.0f * PI) * per;
		if (fabsf(turn) > MAX_TURN_PER_TICK)
			turn = 0.0f;

				/* WORLD MOVE: TURN ABOUT THE CAR, THEN SHIFT */

		const OGLPoint3D pivot = car->Coord;
		OGLMatrix4x4 world;
		OGLMatrix4x4_SetRotate_Y(&world, turn * lead);
		OGLPoint3D turned;
		OGLPoint3D_Transform(&pivot, &world, &turned);
		world.value[M03] = pivot.x + step.x * lead - turned.x;
		world.value[M13] = pivot.y + step.y * lead - turned.y;
		world.value[M23] = pivot.z + step.z * lead - turned.z;

		for (ObjNode *node = car; IsLiveNode(node); node = node->ChainNode)
		{
			OffsetNode(node, &world);
			OffsetNode(node->ShadowNode, &world);
			if (gNumSaved >= MAX_SMOOTH_NODES)
				break;
		}

				/* THE LOCAL PLAYER'S CAMERA MOVES WITH THEIR CAR */

		if (i == gMyNetworkPlayerNum && gNumSplitScreenPanes == 1 && !gCameraSaved)
		{
			OGLCameraPlacement *cam = &gGameView->cameraPlacement[0];
			gSavedCamera = *cam;
			gCameraSaved = true;
			cam->cameraLocation.x += step.x * lead;
			cam->cameraLocation.y += step.y * lead;
			cam->cameraLocation.z += step.z * lead;
			cam->pointOfInterest.x += step.x * lead;
			cam->pointOfInterest.y += step.y * lead;
			cam->pointOfInterest.z += step.z * lead;
		}
	}
}


void NetSmooth_EndDraw(void)
{
	while (gNumSaved > 0)
	{
		gNumSaved--;
		ObjNode *node = gSaved[gNumSaved].node;
		node->BaseTransformMatrix = gSaved[gNumSaved].matrix;
		SetObjectTransformMatrix(node);
	}
	if (gCameraSaved)
	{
		gGameView->cameraPlacement[0] = gSavedCamera;
		gCameraSaved = false;
	}
}
