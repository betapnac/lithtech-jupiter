//
//   (c) 1998-1999 Monolith Productions, Inc.  All Rights Reserved
//
// ---------------------------------------------------------------
//

// Defines structures used by DEdit's Direct3D 9 GPU renderer.
#ifndef __DRAW_D3D_H__
#define __DRAW_D3D_H__

	#include "drawmgr.h"
	#include "regiondoc.h"
	#include "regionview.h"
	#include <d3d9.h>
	#include "edithelpers.h"
	#include "drawbase.h"


	struct GPUWorldVert
	{
		float	x, y, z;
		DWORD	color;
		float	tu, tv;
	};

	struct GPULineVert
	{
		float	x, y, z;
		DWORD	color;
	};

	struct GPUModelVert
	{
		float	x, y, z;
		float	nx, ny, nz;
		float	tu, tv;
	};

	struct GPUScreenVert
	{
		float	sx, sy, sz, rhw;
		DWORD	color;
	};

	#define GPU_WORLDVERT_FVF	(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1)
	#define GPU_LINEVERT_FVF	(D3DFVF_XYZ | D3DFVF_DIFFUSE)
	#define GPU_MODELVERT_FVF	(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1)
	#define GPU_SCREENVERT_FVF	(D3DFVF_XYZRHW | D3DFVF_DIFFUSE)


	class D3DRender : public DrawBase
	{
	public:

					D3DRender(CRegionView *pView);
					~D3DRender();

		BOOL		Init(int deviceNum, int renderMode, CRect *pRect);
		void		Term();

		// Shared D3D9 device & swapchain management
		IDirect3DDevice9*	GetD3D9Device() const;
		const D3DCAPS9&		GetD3D9Caps() const;
		DLink*				GetSharedTexturesList();
		int					GetSharedBindingNumber() const { return 0; }
		void				InvalidateSwapChain();
		bool				RecreateSwapChain();

	// Overrides.
	public:

		void		DrawTagRectPoly();
		void		Draw();
		void		Resize(int width, int height);

		void		DrawFlatPoly2(TLVertex *pPoints, DWORD nPoints, CVector *pNormal, COLORREF color);
		void		DrawTexturedPoly(CEditPoly *pPoly);
		void		DrawTintedTexturedPoly(CEditPoly* pPoly, DWORD nTintColor);

		// Provides full control over rendering a textured polygon (camera-space vertices)
		void		DrawTexturedPoly(	TLVertex* pVerts, uint32 nNumVerts,
										BOOL bTint, DWORD nTintColor, DFileIdent_t *pTextureFile,
										DFileIdent_t *pDetailFile, DWORD nFlatShade, uint32 nClipMask = 0xFFFFFFFF);

		void		DrawLine(TLVertex *pVerts);
		void		DrawVert(CVector &pos, DWORD borderColor, DWORD fillColor, int nSize);

		// Draws a model for the specified object on GPU
		virtual void	DrawModel(CBaseEditObj* pObject, uint32 nMode, CMeshShapeList* pShapeList, LTMatrix& mObjTrans);

		BOOL		ZEnable(BOOL bEnable);

		// GPU scene acceleration overrides used by DrawBase
		virtual bool	HasGPUSceneRenderer() const { return true; }
		virtual void	DrawWorldLine(const LTVector &p1, const LTVector &p2, DWORD color);
		virtual void	FlushWorldLines();
		virtual void	RenderGPUScene();

	public:

		void		InitVars();
		void		SetupCameraProjectionMatrices();
		void		ApplyBlendTintState(BOOL bTint, DWORD nTintColor);
		void		ClearBlendTintState();

	public:

		// Determines if we are going to be displaying lightmaps this update
		bool					m_bDisplayLightMaps;

		// Determines if we will be displaying vertex lit polygons this update
		bool					m_bDisplayVertexLight;

		// Determines if we will be shading the brush polygons this update
		bool					m_bShadePolygons;

		BOOL					m_bPerspectiveProjection;
		BOOL					m_bZEnabled;
		CDibMgr					*m_pDibMgr;
		DLink					m_Link;

		IDirect3DSwapChain9		*m_pSwapChain;
		IDirect3DSurface9		*m_pBackBuffer;
		IDirect3DSurface9		*m_pDepthStencil;

		DWORD					m_SurfaceWidth, m_SurfaceHeight;
		int						m_DeviceNum, m_RenderMode;
		int						m_BindingNumber;

		// Dynamic world-space line batching buffer
		GPULineVert				*m_pLineBatch;
		uint32					m_nLineBatchCount;
		uint32					m_nLineBatchCapacity;

	protected:

		void		InternalDrawTexturedPoly(CEditPoly* pPoly, BOOL bTint, DWORD nTintColor);
		void		DrawSingleBrushGPU(CEditBrush *pBrush, BOOL bSolid, BOOL bWireframe,
										   BOOL bTint, DWORD nTintColor, DWORD nWireColor,
										   uint32 nShadeMode, const LTMatrix *pWorldMat = NULL);
		void		DrawSinglePrefabGPU(CPrefabRef *pPrefabRef, BOOL bSolidPass, BOOL bWirePass);
	};


	// Releases GPU vertex/index buffers cached for a CMeshShape
	void d3d_ReleaseMeshShapeCache(void *pMeshShape);


#endif  // __DRAW_D3D_H__
