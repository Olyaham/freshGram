#pragma once

#include <QtCore/QtGlobal>

#include <utility>

namespace crl {
using time = qint64;
}

namespace base {

class Timer {
public:
	template<typename Callback>
	explicit Timer(Callback &&) {
	}

	void callOnce(crl::time) {
	}

	void callEach(crl::time) {
	}
};

} // namespace base
