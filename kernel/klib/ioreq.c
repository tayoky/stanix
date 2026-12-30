#include <kernel/ioreq.h>

int ioreq_submit(ioreq_t *ioreq) {
	if (!ioreq->ops || !ioreq->ops->submit) {
		return -ENOTSUP;
	}
	// create a new ref for the submission
	ioreq_ref(ioreq);
	int ret = ioreq->ops->submit(ioreq);
	if (ret < 0) {
		ioreq_release(ioreq);
	}
	return ret;
}

int ioreq_submit_sync(ioreq_t *ioreq) {
	ioreq_ref(ioreq);
	int ret = ioreq_submit(ioreq);
	if (ret >= 0) {
		ret = ioreq_wait(ioreq);
		if (ret < 0) {
			ioreq_cancel(ioreq);
		}
	}
	ioreq_release(ioreq);
	return ret;
}

int ioreq_submit_sync_interruptible(ioreq_t *ioreq) {
	ioreq_ref(ioreq);
	int ret = ioreq_submit(ioreq);
	if (ret >= 0) {
		ret = ioreq_wait_interruptible(ioreq);
		if (ret < 0) {
			ioreq_cancel(ioreq);
		}
	}

	ioreq_release(ioreq);
	return ret;
}

void ioreq_finish(ioreq_t *ioreq, int ret) {
	ioreq->ret = ret;
	if (ioreq->callback) {
		ioreq->callback(ioreq, ioreq->data);
	}
	oneshot_signal(&ioreq->oneshot);
	if (ioreq->ops && ioreq->ops->finish) {
		ioreq->ops->finish(ioreq);
	}
	ioreq_release(ioreq);
}

// TODO : should we submit multiple even on success ?
void ioreq_queue_submit_pending(ioreq_queue_t *queue) {
	spinlock_acquire(&queue->lock);
	while (!list_is_empty(&queue->pendings)) {
		ioreq_t *ioreq = container_of(queue->pendings.first, ioreq_t, node);
		list_remove(&queue->pendings, &ioreq->node);
		spinlock_release(&queue->lock);
		if (!ioreq->ops || !ioreq->ops->submit) {
			ioreq_finish(ioreq, -EOPNOTSUPP);
			spinlock_acquire(&queue->lock);
			continue;
		}
		int ret = ioreq->ops->submit(ioreq);
		if (ret < 0) {
			ioreq_finish(ioreq, ret);
			spinlock_acquire(&queue->lock);
			continue;
		}
		spinlock_acquire(&queue->lock);
		break;
	}
	spinlock_release(&queue->lock);
}
