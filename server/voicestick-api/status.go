package main

// 反馈工单状态（来源：Doc/Plan/cloud-feedback-server.md §3：
// 「status 初期使用 new / triaged / resolved / closed」）。
// 注意：提交接口成功响应里的 status 字面量是 "received"（面向客户端的确认语义），
// 与落库状态 new 不同，见 handlers.go。
const (
	statusNew      = "new"
	statusTriaged  = "triaged"
	statusResolved = "resolved"
	statusClosed   = "closed"
)

var validStatuses = map[string]struct{}{
	statusNew:      {},
	statusTriaged:  {},
	statusResolved: {},
	statusClosed:   {},
}

func isValidStatus(status string) bool {
	_, ok := validStatuses[status]
	return ok
}
