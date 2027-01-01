package kb

import "testing"

func TestCodeGraphRouteStorageOrientationAndImpact(t *testing.T) {
	files := []IndexedSourceFile{
		{
			Path:    "api/orders.go",
			Imports: []string{"store/orders_repo.go"},
			Content: `mux.HandleFunc("/v1/orders", handleOrders)`,
		},
		{
			Path:    "store/orders_repo.go",
			Imports: []string{"api/orders.go"}, // deliberate cycle for orientation test
			Content: `SELECT * FROM orders; INSERT INTO audit_events VALUES (1);`,
		},
		{
			Path:    "legacy/spring/a/b/c/Controller.java",
			Content: `@RequestMapping("/legacy") class C {}`,
		},
	}

	g := ExtractArchGraph(files)
	orient := BuildRepoOrientation(g, 3)

	if orient.RouteCount != 1 || orient.StorageCount != 2 || orient.FileCount != 3 {
		t.Fatalf("unexpected surface counts: %+v", orient)
	}
	if len(orient.Cycles) != 1 {
		t.Fatalf("expected 1 import cycle, got %+v", orient.Cycles)
	}
	if len(orient.CoverageGaps) != 1 {
		t.Fatalf("expected 1 coverage gap for @RequestMapping, got %+v", orient.CoverageGaps)
	}
	if len(orient.DepthOutliers) != 1 || orient.DepthOutliers[0] != "legacy/spring/a/b/c/Controller.java" {
		t.Fatalf("expected depth outlier, got %+v", orient.DepthOutliers)
	}

	// Architectural impact from orders_repo reaches storage at distance 1 (high) and route at distance 2 (high).
	groups := ComputeArchitecturalImpact(g, "store/orders_repo.go", 3)
	foundD1High := false
	foundD2High := false
	for _, grp := range groups {
		if grp.Distance == 1 && grp.Criticality == "high" && len(grp.Nodes) == 2 {
			foundD1High = true
		}
		if grp.Distance == 2 && grp.Criticality == "high" && grp.Nodes[0] == "route:/v1/orders" {
			foundD2High = true
		}
	}
	if !foundD1High || !foundD2High {
		t.Fatalf("unexpected impact groups: %+v", groups)
	}
}
