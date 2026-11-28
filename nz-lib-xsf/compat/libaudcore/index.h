/* nz-lib-xsf: the parts of Audacious' Index<T> that its PSF code uses */
#pragma once
#include <vector>
template<class T> class Index {
public:
	Index() {}
	explicit Index(std::vector<T> &&v) : d(std::move(v)) {}
	T *begin() { return d.data(); }
	const T *begin() const { return d.data(); }
	int len() const { return (int)d.size(); }
	void clear() { d.clear(); }
private:
	std::vector<T> d;
};
