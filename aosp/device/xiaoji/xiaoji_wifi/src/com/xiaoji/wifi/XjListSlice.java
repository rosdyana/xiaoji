/*
 * Copyright (C) 2026 XiaoJI
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package com.xiaoji.wifi;

import android.os.Parcel;
import android.os.Parcelable;

import java.util.ArrayList;
import java.util.List;

/**
 * Stands in for com.android.modules.utils.ParceledListSlice (jarjar'd in the Wi-Fi APEX) in IWifiManager, so the
 * copied AIDL does not need that class. The wire form is BaseParceledListSlice's, for the sizes xiaoji sends:
 * writeInt(N); if N > 0: the first element's class name (what Parcel.writeParcelableCreator writes), then per
 * element writeInt(1) and the element. Lists too big for one transaction are not split (BaseParceledListSlice
 * would hand the rest to a retriever binder); xiaoji's lists stay small.
 */
public final class XjListSlice implements Parcelable {
    private final List<Parcelable> mList;

    public XjListSlice(List<? extends Parcelable> list) {
        mList = new ArrayList<>(list);
    }

    public List<Parcelable> getList() {
        return mList;
    }

    @Override
    public int describeContents() {
        int contents = 0;
        for (Parcelable p : mList) {
            contents |= p.describeContents();
        }
        return contents;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        final int n = mList.size();
        dest.writeInt(n);
        if (n == 0) {
            return;
        }
        final Class<?> elementClass = mList.get(0).getClass();
        dest.writeString(elementClass.getName());
        for (Parcelable p : mList) {
            if (p.getClass() != elementClass) {
                throw new IllegalArgumentException("Can't parcel " + p.getClass().getName()
                        + " in a list of " + elementClass.getName());
            }
            dest.writeInt(1);
            p.writeToParcel(dest, flags);
        }
    }

    public static final Creator<XjListSlice> CREATOR = new Creator<XjListSlice>() {
        @Override
        public XjListSlice createFromParcel(Parcel in) {
            return read(in, XjListSlice.class.getClassLoader());
        }

        @Override
        public XjListSlice[] newArray(int size) {
            return new XjListSlice[size];
        }
    };

    private static XjListSlice read(Parcel in, ClassLoader loader) {
        final int n = in.readInt();
        final List<Parcelable> items = new ArrayList<>(Math.max(n, 0));
        if (n <= 0) {
            return new XjListSlice(items);
        }
        final String name = in.readString();
        final Creator<?> creator;
        try {
            Class<?> c = Class.forName(name, false, loader);
            creator = (Creator<?>) c.getField("CREATOR").get(null);
        } catch (ReflectiveOperationException e) {
            throw new IllegalArgumentException("No CREATOR for " + name, e);
        }
        for (int i = 0; i < n; i++) {
            if (in.readInt() == 0) {
                break;  // a retriever follows in BaseParceledListSlice; never sent by xiaoji
            }
            items.add((Parcelable) creator.createFromParcel(in));
        }
        return new XjListSlice(items);
    }
}
